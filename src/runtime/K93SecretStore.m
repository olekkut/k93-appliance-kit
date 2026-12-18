#import "runtime/K93SecretStore.h"

#import <Security/Security.h>
#include "core/K93Crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

NSString * const K93SecretStoreErrorDomain = @"K93SecretStoreErrorDomain";

static const OSStatus kK93ErrSecMissingEntitlement = (OSStatus)-34018;
static const uint32_t kK93VaultPBKDF2Iterations    = 10000u;
static const size_t   kK93VaultMaxFileBytes        = 8u * 1024u * 1024u;
static const char     kK93VaultAAD[]               = "K93SecretStoreVault-v1";
static unsigned long  kK93SecretAtomicSeq          = 0UL;

static NSError *k93_secret_error(K93SecretStoreErrorCode code, NSString *message, OSStatus osStatus) {
    NSMutableDictionary *info = [NSMutableDictionary dictionaryWithCapacity:2];
    if (message.length > 0) {
        info[NSLocalizedDescriptionKey] = message;
    }
    if (osStatus != errSecSuccess) {
        info[@"OSStatus"] = @((NSInteger)osStatus);
    }
    return [NSError errorWithDomain:K93SecretStoreErrorDomain code:code userInfo:info];
}

static BOOL k93_is_keychain_unavailable(OSStatus status) {
    /* Only fall back to encrypted file vault on permanent entitlement/environment absence.
     * Transient lock/auth/IO failures (errSecInteractionNotAllowed, errSecAuthFailed, errSecIO)
     * must fail closed so secrets cannot split-brain or resurrect across Keychain lock states. */
    return (status == kK93ErrSecMissingEntitlement ||
            status == errSecNotAvailable ||
            status == errSecUnimplemented);
}

static void k93_apply_vault_file_protection(NSString *path, BOOL isDirectory) {
    if (path.length == 0) return;
    NSURL *url = [NSURL fileURLWithPath:path isDirectory:isDirectory];
    if (url) {
        (void)[url setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
    }
    if (!isDirectory) {
        NSDictionary *attrs = @{
            NSFileProtectionKey : NSFileProtectionCompleteUntilFirstUserAuthentication,
            NSFilePosixPermissions : @(0600),
        };
        (void)[[NSFileManager defaultManager] setAttributes:attrs ofItemAtPath:path error:nil];
    }
}

static BOOL k93_ensure_vault_parent_dir(NSString *filePath, NSError * _Nullable * _Nullable error) {
    NSString *parentDir = [filePath stringByDeletingLastPathComponent];
    if (parentDir.length == 0) return YES;

    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL isDir = NO;
    BOOL existed = [fm fileExistsAtPath:parentDir isDirectory:&isDir];
    if (existed) {
        if (!isDir) {
            if (error) {
                *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                          @"Encrypted secret vault parent path is not a directory",
                                          errSecSuccess);
            }
            return NO;
        }
        if ([parentDir.lastPathComponent isEqualToString:@"K93Secrets"]) {
            k93_apply_vault_file_protection(parentDir, YES);
        }
        return YES;
    }

    NSDictionary *dirAttrs = @{ NSFilePosixPermissions : @(0700) };
    NSError *dirErr = nil;
    if (![fm createDirectoryAtPath:parentDir
       withIntermediateDirectories:YES
                        attributes:dirAttrs
                             error:&dirErr]) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Failed to create encrypted secret vault directory",
                                      errSecSuccess);
        }
        return NO;
    }
    const char *dirCPath = [parentDir fileSystemRepresentation];
    if (dirCPath) {
        (void)chmod(dirCPath, 0700);
    }
    k93_apply_vault_file_protection(parentDir, YES);
    return YES;
}

static NSString *k93_default_service_name(void) {
    NSString *bid = [[NSBundle mainBundle] bundleIdentifier];
    if (bid.length > 0) {
        return bid;
    }
    NSString *proc = [[NSProcessInfo processInfo] processName];
    if (proc.length > 0) {
        return [NSString stringWithFormat:@"org.olekkut.k93.%@", proc];
    }
    return @"org.olekkut.k93appliancekit";
}

static NSString *k93_default_fallback_path(NSString *service) {
    NSArray<NSString *> *appSup = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    NSString *baseDir = appSup.firstObject;
    if (baseDir.length == 0) {
        NSArray<NSString *> *docs = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES);
        baseDir = docs.firstObject;
    }
    if (baseDir.length == 0) {
        baseDir = NSTemporaryDirectory();
    }
    NSString *secretsDir = [baseDir stringByAppendingPathComponent:@"K93Secrets"];

    /* Derive a clean filename suffix from SHA-256(service) so service names with slashes/spaces stay safe. */
    const char *svcUTF8 = service.UTF8String ? service.UTF8String : "default";
    uint8_t hash[K93_SHA256_DIGEST_LEN];
    char hex[K93_SHA256_DIGEST_LEN * 2u + 1u];
    k93_sha256(svcUTF8, strlen(svcUTF8), hash);
    if (k93_hex_encode(hash, 8u, hex, sizeof(hex)) != 0) {
        return [secretsDir stringByAppendingPathComponent:@"vault_default.k93s"];
    }
    NSString *filename = [NSString stringWithFormat:@"vault_%s.k93s", hex];
    return [secretsDir stringByAppendingPathComponent:filename];
}

static void k93_append_sysctl_string(NSMutableData *buf, const char *name) {
    size_t sz = 0;
    if (sysctlbyname(name, NULL, &sz, NULL, 0) != 0 || sz == 0 || sz > 256u) {
        return;
    }
    char tmp[256];
    if (sysctlbyname(name, tmp, &sz, NULL, 0) == 0 && sz > 0) {
        [buf appendBytes:tmp length:sz];
        const uint8_t sep = '|';
        [buf appendBytes:&sep length:1];
    }
}

static int k93_secret_atomic_write_0600(const char *path, const uint8_t *data, size_t len) {
    if (!path || path[0] == '\0' || (len > 0 && !data)) {
        errno = EINVAL;
        return -1;
    }
    size_t path_len = strlen(path);
    if (path_len > SIZE_MAX - 64u) {
        errno = ENAMETOOLONG;
        return -1;
    }

    size_t tmp_cap = path_len + 64u;
    char *tmp_path = (char *)malloc(tmp_cap);
    if (!tmp_path) {
        errno = ENOMEM;
        return -1;
    }

    int fd = -1;
    long pid = (long)getpid();
    int open_flags = O_WRONLY | O_CREAT | O_EXCL | O_TRUNC;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    for (int attempt = 0; attempt < 32; attempt++) {
        unsigned long seq = __sync_add_and_fetch(&kK93SecretAtomicSeq, 1UL);
        int n = snprintf(tmp_path, tmp_cap, "%s.tmp.%ld.%lu", path, pid, seq);
        if (n <= 0 || (size_t)n >= tmp_cap) {
            free(tmp_path);
            errno = ENAMETOOLONG;
            return -1;
        }
        fd = open(tmp_path, open_flags, 0600);
        if (fd >= 0) {
            break;
        }
        if (errno != EEXIST) {
            int saved = errno;
            free(tmp_path);
            errno = saved;
            return -1;
        }
    }
    if (fd < 0) {
        free(tmp_path);
        errno = EEXIST;
        return -1;
    }

    (void)fchmod(fd, 0600);

    size_t written = 0;
    while (written < len) {
        ssize_t w = write(fd, data + written, len - written);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            int saved = errno;
            (void)close(fd);
            (void)unlink(tmp_path);
            free(tmp_path);
            errno = saved;
            return -1;
        }
        if (w == 0) {
            (void)close(fd);
            (void)unlink(tmp_path);
            free(tmp_path);
            errno = EIO;
            return -1;
        }
        written += (size_t)w;
    }

    while (fsync(fd) != 0) {
        if (errno == EINTR) {
            continue;
        }
        int saved = errno;
        (void)close(fd);
        (void)unlink(tmp_path);
        free(tmp_path);
        errno = saved;
        return -1;
    }
    if (close(fd) != 0) {
        int saved = errno;
        (void)unlink(tmp_path);
        free(tmp_path);
        errno = saved;
        return -1;
    }

    if (rename(tmp_path, path) != 0) {
        int saved = errno;
        (void)unlink(tmp_path);
        free(tmp_path);
        errno = saved;
        return -1;
    }
    (void)chmod(path, 0600);
    free(tmp_path);

    /* Best-effort parent directory fsync for power-loss durability. */
    const char *slash = strrchr(path, '/');
    if (slash && slash > path) {
        size_t dir_len = (size_t)(slash - path);
        char *dir_path = (char *)malloc(dir_len + 1u);
        if (dir_path) {
            memcpy(dir_path, path, dir_len);
            dir_path[dir_len] = '\0';
            int dflags = O_RDONLY;
#ifdef O_DIRECTORY
            dflags |= O_DIRECTORY;
#endif
#ifdef O_CLOEXEC
            dflags |= O_CLOEXEC;
#endif
            int dfd = open(dir_path, dflags);
            if (dfd >= 0) {
                while (fsync(dfd) != 0 && errno == EINTR) {
                }
                (void)close(dfd);
            }
            free(dir_path);
        }
    }
    return 0;
}

@interface K93SecretStore () {
    NSLock *_lock;
    NSString *_defaultService;
    NSString *_fallbackFilePath;
    K93SecretStoreBackend _backendMode;
    BOOL _usingEncryptedFileFallback;
    NSMutableData *_explicitMasterKeyMaterial;
    uint8_t _vaultKey[K93_AES256_KEY_LEN];
    BOOL _vaultKeyReady;
}
@end

@implementation K93SecretStore

+ (instancetype)sharedStore {
    static K93SecretStore *shared = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        shared = [[K93SecretStore alloc] initWithService:k93_default_service_name()
                                             backendMode:K93SecretStoreBackendAuto
                                        fallbackFilePath:nil
                                       masterKeyMaterial:nil];
    });
    return shared;
}

- (instancetype)init {
    return [self initWithService:k93_default_service_name()
                     backendMode:K93SecretStoreBackendAuto
                fallbackFilePath:nil
               masterKeyMaterial:nil];
}

- (instancetype)initWithService:(NSString *)service {
    return [self initWithService:service
                     backendMode:K93SecretStoreBackendAuto
                fallbackFilePath:nil
               masterKeyMaterial:nil];
}

- (instancetype)initWithService:(NSString *)service
                    backendMode:(K93SecretStoreBackend)backendMode
               fallbackFilePath:(nullable NSString *)fallbackFilePath {
    return [self initWithService:service
                     backendMode:backendMode
                fallbackFilePath:fallbackFilePath
               masterKeyMaterial:nil];
}

- (instancetype)initWithService:(NSString *)service
                    backendMode:(K93SecretStoreBackend)backendMode
               fallbackFilePath:(nullable NSString *)fallbackFilePath
              masterKeyMaterial:(nullable NSData *)masterKeyMaterial {
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _defaultService = (service.length > 0) ? [service copy] : [k93_default_service_name() copy];
        _backendMode = backendMode;
        _usingEncryptedFileFallback = (backendMode == K93SecretStoreBackendEncryptedFileOnly);
        _fallbackFilePath = (fallbackFilePath.length > 0)
            ? [fallbackFilePath copy]
            : [k93_default_fallback_path(_defaultService) copy];
        _explicitMasterKeyMaterial = (masterKeyMaterial.length > 0) ? [masterKeyMaterial mutableCopy] : nil;
        memset(_vaultKey, 0, sizeof(_vaultKey));
        _vaultKeyReady = NO;
    }
    return self;
}

- (void)dealloc {
    if (_explicitMasterKeyMaterial.length > 0) {
        k93_secure_zero(_explicitMasterKeyMaterial.mutableBytes, (size_t)_explicitMasterKeyMaterial.length);
        _explicitMasterKeyMaterial = nil;
    }
    k93_secure_zero(_vaultKey, sizeof(_vaultKey));
}

- (NSString *)defaultService {
    return _defaultService;
}

- (NSString *)fallbackFilePath {
    return _fallbackFilePath;
}

- (K93SecretStoreBackend)backendMode {
    return _backendMode;
}

- (BOOL)usingEncryptedFileFallback {
    [_lock lock];
    BOOL v = _usingEncryptedFileFallback;
    [_lock unlock];
    return v;
}

- (NSString *)effectiveService:(nullable NSString *)service {
    return (service.length > 0) ? service : _defaultService;
}

/* =========================================================================
 * Deterministic Per-Device / Per-App Key Derivation (Locked)
 * ========================================================================= */

- (BOOL)ensureVaultKeyLocked:(NSError * _Nullable * _Nullable)error {
    if (_vaultKeyReady) {
        return YES;
    }

    static const uint8_t pbkdf2_salt[16] = {
        0x4b, 0x39, 0x33, 0x53, 0x65, 0x63, 0x72, 0x65,
        0x74, 0x56, 0x61, 0x75, 0x6c, 0x74, 0x76, 0x32
    };

    NSMutableData *rawMaterial = [NSMutableData dataWithCapacity:256];
    if (_explicitMasterKeyMaterial.length > 0) {
        [rawMaterial appendData:_explicitMasterKeyMaterial];
    } else {
        /* Mix a per-vault 256-bit random sidecar key (0600, excluded from backup) when available
         * or when creating a new vault, so device/path metadata is never the sole entropy source. */
        NSString *keyPath = [_fallbackFilePath stringByAppendingString:@".key"];
        const char *kcpath = [keyPath fileSystemRepresentation];
        const char *vcpath = [_fallbackFilePath fileSystemRepresentation];
        uint8_t randKey[32];
        BOOL haveRandKey = NO;
        if (kcpath && kcpath[0] != '\0') {
            int kflags = O_RDONLY;
#ifdef O_NOFOLLOW
            kflags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
            kflags |= O_CLOEXEC;
#endif
            int kfd = open(kcpath, kflags);
            if (kfd >= 0) {
                struct stat kst;
                if (fstat(kfd, &kst) == 0 && S_ISREG(kst.st_mode) && kst.st_size == (off_t)sizeof(randKey)) {
                    size_t got = 0u;
                    while (got < sizeof(randKey)) {
                        ssize_t r = read(kfd, randKey + got, sizeof(randKey) - got);
                        if (r < 0 && errno == EINTR) continue;
                        if (r <= 0) break;
                        got += (size_t)r;
                    }
                    haveRandKey = (got == sizeof(randKey));
                }
                (void)close(kfd);
            } else if (errno == ENOENT) {
                /* Only generate a fresh sidecar key if no legacy vault already exists without one. */
                struct stat vst;
                BOOL legacyVaultExists = (vcpath && lstat(vcpath, &vst) == 0 && vst.st_size > 0);
                if (!legacyVaultExists &&
                    k93_ensure_vault_parent_dir(keyPath, nil) &&
                    k93_random_bytes(randKey, sizeof(randKey)) == 0) {
                    if (k93_secret_atomic_write_0600(kcpath, randKey, sizeof(randKey)) == 0) {
                        k93_apply_vault_file_protection(keyPath, NO);
                        haveRandKey = YES;
                    }
                }
            }
        }
        if (haveRandKey) {
            [rawMaterial appendBytes:randKey length:sizeof(randKey)];
        }
        k93_secure_zero(randKey, sizeof(randKey));

        k93_append_sysctl_string(rawMaterial, "hw.machine");
        k93_append_sysctl_string(rawMaterial, "hw.model");

        struct statfs sfs;
        memset(&sfs, 0, sizeof(sfs));
        if (statfs("/", &sfs) == 0) {
            uint32_t fsid[2];
            fsid[0] = (uint32_t)sfs.f_fsid.val[0];
            fsid[1] = (uint32_t)sfs.f_fsid.val[1];
            [rawMaterial appendBytes:fsid length:sizeof(fsid)];
        }

        uint32_t uid = (uint32_t)getuid();
        [rawMaterial appendBytes:&uid length:sizeof(uid)];

        NSString *bid = [[NSBundle mainBundle] bundleIdentifier];
        if (bid.length > 0) {
            NSData *bidData = [bid dataUsingEncoding:NSUTF8StringEncoding];
            if (bidData) {
                [rawMaterial appendData:bidData];
            }
        }
        NSString *home = NSHomeDirectory();
        if (home.length > 0) {
            NSData *homeData = [home dataUsingEncoding:NSUTF8StringEncoding];
            if (homeData) {
                [rawMaterial appendData:homeData];
            }
        }
        NSData *svcData = [_defaultService dataUsingEncoding:NSUTF8StringEncoding];
        if (svcData) {
            [rawMaterial appendData:svcData];
        }
    }

    if (rawMaterial.length == 0) {
        const char fallbackSeed[] = "K93SecretStore-Fallback";
        [rawMaterial appendBytes:fallbackSeed length:sizeof(fallbackSeed) - 1u];
    }

    uint8_t stretched[K93_AES256_KEY_LEN];
    int rc = k93_pbkdf2_hmac_sha256(rawMaterial.bytes,
                                    (size_t)rawMaterial.length,
                                    pbkdf2_salt,
                                    sizeof(pbkdf2_salt),
                                    kK93VaultPBKDF2Iterations,
                                    stretched,
                                    sizeof(stretched));
    k93_secure_zero(rawMaterial.mutableBytes, (size_t)rawMaterial.length);

    if (rc != 0) {
        k93_secure_zero(stretched, sizeof(stretched));
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCryptoFailure,
                                      @"Failed to stretch encrypted secret vault key",
                                      errSecSuccess);
        }
        return NO;
    }

    const char *domain = _defaultService.UTF8String ? _defaultService.UTF8String : "default";
    rc = k93_secret_derive_key(stretched,
                               sizeof(stretched),
                               pbkdf2_salt,
                               sizeof(pbkdf2_salt),
                               domain,
                               _vaultKey);
    k93_secure_zero(stretched, sizeof(stretched));

    if (rc != 0) {
        k93_secure_zero(_vaultKey, sizeof(_vaultKey));
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCryptoFailure,
                                      @"Failed to derive encrypted secret vault key",
                                      errSecSuccess);
        }
        return NO;
    }

    if (_explicitMasterKeyMaterial.length > 0) {
        k93_secure_zero(_explicitMasterKeyMaterial.mutableBytes, (size_t)_explicitMasterKeyMaterial.length);
        _explicitMasterKeyMaterial = nil;
    }

    _vaultKeyReady = YES;
    return YES;
}

/* =========================================================================
 * AES-256-GCM Encrypted File Vault Persistence (Locked)
 * ========================================================================= */

- (nullable NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *)loadEncryptedVaultLocked:(NSError * _Nullable * _Nullable)error {
    const char *cpath = [_fallbackFilePath fileSystemRepresentation];
    if (!cpath || cpath[0] == '\0') {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Invalid encrypted vault file path",
                                      errSecSuccess);
        }
        return nil;
    }

    int oflags = O_RDONLY;
#ifdef O_NOFOLLOW
    oflags |= O_NOFOLLOW;
#endif
#ifdef O_CLOEXEC
    oflags |= O_CLOEXEC;
#endif
    int fd = open(cpath, oflags);
    if (fd < 0) {
        if (errno == ENOENT) {
            return [NSMutableDictionary dictionary];
        }
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Unable to open encrypted secret vault",
                                      errSecSuccess);
        }
        return nil;
    }

    struct stat st;
    if (fstat(fd, &st) != 0) {
        (void)close(fd);
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Unable to stat encrypted secret vault",
                                      errSecSuccess);
        }
        return nil;
    }
    if (!S_ISREG(st.st_mode)) {
        (void)close(fd);
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Encrypted secret vault is not a regular file",
                                      errSecSuccess);
        }
        return nil;
    }
    if (st.st_size < (off_t)K93_SECRET_ENVELOPE_OVERHEAD ||
        (uint64_t)st.st_size > (uint64_t)kK93VaultMaxFileBytes) {
        (void)close(fd);
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCorruptedVault,
                                      @"Encrypted secret vault is truncated or exceeds size limit",
                                      errSecSuccess);
        }
        return nil;
    }

    size_t fileLen = (size_t)st.st_size;
    NSMutableData *encData = [NSMutableData dataWithLength:fileLen];
    if (!encData) {
        (void)close(fd);
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Out of memory reading encrypted secret vault",
                                      errSecSuccess);
        }
        return nil;
    }
    uint8_t *dst = (uint8_t *)encData.mutableBytes;
    size_t got = 0u;
    while (got < fileLen) {
        ssize_t r = read(fd, dst + got, fileLen - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            (void)close(fd);
            if (error) {
                *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                          @"Failed reading encrypted secret vault",
                                          errSecSuccess);
            }
            return nil;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    (void)close(fd);

    if (got != fileLen || got < K93_SECRET_ENVELOPE_OVERHEAD) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCorruptedVault,
                                      @"Encrypted secret vault is truncated or unreadable",
                                      errSecSuccess);
        }
        return nil;
    }

    if (![self ensureVaultKeyLocked:error]) {
        return nil;
    }

    size_t maxPtLen = (size_t)encData.length - K93_SECRET_ENVELOPE_OVERHEAD;
    NSMutableData *ptData = [NSMutableData dataWithLength:(maxPtLen > 0 ? maxPtLen : 1u)];
    size_t ptLen = 0;
    int rc = k93_secret_envelope_open(_vaultKey,
                                      (const uint8_t *)kK93VaultAAD,
                                      sizeof(kK93VaultAAD) - 1u,
                                      (const uint8_t *)encData.bytes,
                                      (size_t)encData.length,
                                      (uint8_t *)ptData.mutableBytes,
                                      maxPtLen,
                                      &ptLen);
    if (rc != 0) {
        k93_secure_zero(ptData.mutableBytes, (size_t)ptData.length);
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCorruptedVault,
                                      @"Encrypted secret vault authentication failed",
                                      errSecSuccess);
        }
        return nil;
    }

    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *servicesMap = nil;
    @autoreleasepool {
        NSData *jsonSlice = [NSData dataWithBytesNoCopy:ptData.mutableBytes length:ptLen freeWhenDone:NO];
        NSError *jsonErr = nil;
        id parsed = [NSJSONSerialization JSONObjectWithData:jsonSlice options:0 error:&jsonErr];
        if (!jsonErr && [parsed isKindOfClass:[NSDictionary class]]) {
            NSDictionary *root = (NSDictionary *)parsed;
            id servicesObj = root[@"s"];
            if ([servicesObj isKindOfClass:[NSDictionary class]]) {
                servicesMap = [NSMutableDictionary dictionary];
                NSDictionary *rawServices = (NSDictionary *)servicesObj;
                for (id svcKey in rawServices) {
                    if (![svcKey isKindOfClass:[NSString class]]) {
                        continue;
                    }
                    id acctObj = rawServices[svcKey];
                    if (![acctObj isKindOfClass:[NSDictionary class]]) {
                        continue;
                    }
                    NSMutableDictionary<NSString *, NSString *> *accts = [NSMutableDictionary dictionary];
                    NSDictionary *rawAccts = (NSDictionary *)acctObj;
                    for (id acctKey in rawAccts) {
                        id valObj = rawAccts[acctKey];
                        if ([acctKey isKindOfClass:[NSString class]] && [valObj isKindOfClass:[NSString class]]) {
                            accts[(NSString *)acctKey] = (NSString *)valObj;
                        }
                    }
                    servicesMap[(NSString *)svcKey] = accts;
                }
            }
        }
    }

    k93_secure_zero(ptData.mutableBytes, (size_t)ptData.length);

    if (!servicesMap) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCorruptedVault,
                                      @"Encrypted secret vault payload is malformed",
                                      errSecSuccess);
        }
        return nil;
    }
    return servicesMap;
}

- (BOOL)saveEncryptedVaultLocked:(NSDictionary<NSString *, NSDictionary<NSString *, NSString *> *> *)servicesMap
                           error:(NSError * _Nullable * _Nullable)error {
    if (![self ensureVaultKeyLocked:error]) {
        return NO;
    }

    if (!k93_ensure_vault_parent_dir(_fallbackFilePath, error)) {
        return NO;
    }

    const char *cpath = [_fallbackFilePath fileSystemRepresentation];
    if (!cpath || cpath[0] == '\0') {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Invalid encrypted vault file path",
                                      errSecSuccess);
        }
        return NO;
    }

    BOOL ok = NO;
    NSError *localErr = nil;
    @autoreleasepool {
        NSDictionary *root = @{ @"v" : @(1), @"s" : (servicesMap ? servicesMap : @{}) };
        NSError *jsonErr = nil;
        NSData *jsonData = [NSJSONSerialization dataWithJSONObject:root options:0 error:&jsonErr];
        if (!jsonData || jsonErr) {
            localErr = k93_secret_error(K93SecretStoreErrorEncodingFailure,
                                        @"Failed to encode encrypted secret vault payload",
                                        errSecSuccess);
        } else {
            size_t ptLen = (size_t)jsonData.length;
            if (ptLen > SIZE_MAX - K93_SECRET_ENVELOPE_OVERHEAD ||
                ptLen + K93_SECRET_ENVELOPE_OVERHEAD > kK93VaultMaxFileBytes) {
                localErr = k93_secret_error(K93SecretStoreErrorIOFailure,
                                            @"Encrypted secret vault exceeds maximum size limit",
                                            errSecSuccess);
            } else {
                size_t envCap = ptLen + K93_SECRET_ENVELOPE_OVERHEAD;
                uint8_t *envBuf = (uint8_t *)malloc(envCap);
                if (!envBuf) {
                    localErr = k93_secret_error(K93SecretStoreErrorIOFailure,
                                                @"Out of memory sealing secret vault",
                                                errSecSuccess);
                } else {
                    size_t envLen = 0;
                    int rc = k93_secret_envelope_seal(_vaultKey,
                                                      (const uint8_t *)kK93VaultAAD,
                                                      sizeof(kK93VaultAAD) - 1u,
                                                      (const uint8_t *)jsonData.bytes,
                                                      ptLen,
                                                      envBuf,
                                                      envCap,
                                                      &envLen);
                    if (rc != 0) {
                        localErr = k93_secret_error(K93SecretStoreErrorCryptoFailure,
                                                    @"Failed to encrypt secret vault envelope",
                                                    errSecSuccess);
                    } else if (k93_secret_atomic_write_0600(cpath, envBuf, envLen) != 0) {
                        localErr = k93_secret_error(K93SecretStoreErrorIOFailure,
                                                    @"Failed to write encrypted secret vault atomically",
                                                    errSecSuccess);
                    } else {
                        k93_apply_vault_file_protection(_fallbackFilePath, NO);
                        ok = YES;
                    }
                    k93_secure_zero(envBuf, envCap);
                    free(envBuf);
                }
            }
        }
    }

    if (!ok && error) {
        *error = localErr;
    }
    return ok;
}

- (BOOL)fileVaultSetDataLocked:(NSData *)secretData
                    forAccount:(NSString *)account
                       service:(NSString *)service
                         error:(NSError * _Nullable * _Nullable)error {
    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *vault =
        [self loadEncryptedVaultLocked:error];
    if (!vault) {
        return NO;
    }

    NSMutableDictionary<NSString *, NSString *> *svcDict = vault[service];
    if (!svcDict) {
        svcDict = [NSMutableDictionary dictionary];
        vault[service] = svcDict;
    }
    NSString *b64 = [secretData base64EncodedStringWithOptions:0];
    if (!b64) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorEncodingFailure,
                                      @"Failed to base64-encode secret value",
                                      errSecSuccess);
        }
        return NO;
    }
    svcDict[account] = b64;
    return [self saveEncryptedVaultLocked:vault error:error];
}

- (nullable NSData *)fileVaultDataForAccountLocked:(NSString *)account
                                           service:(NSString *)service
                                             error:(NSError * _Nullable * _Nullable)error {
    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *vault =
        [self loadEncryptedVaultLocked:error];
    if (!vault) {
        return nil;
    }
    NSString *b64 = vault[service][account];
    if (!b64) {
        return nil;
    }
    NSData *decoded = [[NSData alloc] initWithBase64EncodedString:b64 options:0];
    if (!decoded && b64.length > 0) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorCorruptedVault,
                                      @"Corrupted secret entry in encrypted vault",
                                      errSecSuccess);
        }
        return nil;
    }
    return decoded ? decoded : [NSData data];
}

- (BOOL)fileVaultDeleteAccountLocked:(NSString *)account
                             service:(NSString *)service
                               error:(NSError * _Nullable * _Nullable)error {
    const char *cpath = [_fallbackFilePath fileSystemRepresentation];
    if (!cpath || cpath[0] == '\0') {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Invalid encrypted vault file path",
                                      errSecSuccess);
        }
        return NO;
    }
    struct stat st;
    if (lstat(cpath, &st) != 0) {
        if (errno == ENOENT) {
            return YES;
        }
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Unable to stat encrypted secret vault",
                                      errSecSuccess);
        }
        return NO;
    }

    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *vault =
        [self loadEncryptedVaultLocked:error];
    if (!vault) {
        return NO;
    }
    NSMutableDictionary<NSString *, NSString *> *svcDict = vault[service];
    if (!svcDict || !svcDict[account]) {
        return YES;
    }
    [svcDict removeObjectForKey:account];
    if (svcDict.count == 0) {
        [vault removeObjectForKey:service];
    }
    return [self saveEncryptedVaultLocked:vault error:error];
}

- (BOOL)fileVaultDeleteAllForServiceLocked:(NSString *)service
                                     error:(NSError * _Nullable * _Nullable)error {
    const char *cpath = [_fallbackFilePath fileSystemRepresentation];
    if (!cpath || cpath[0] == '\0') {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Invalid encrypted vault file path",
                                      errSecSuccess);
        }
        return NO;
    }
    struct stat st;
    if (lstat(cpath, &st) != 0) {
        if (errno == ENOENT) {
            return YES;
        }
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Unable to stat encrypted secret vault",
                                      errSecSuccess);
        }
        return NO;
    }

    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *vault =
        [self loadEncryptedVaultLocked:error];
    if (!vault) {
        return NO;
    }
    if (!vault[service]) {
        return YES;
    }
    [vault removeObjectForKey:service];
    return [self saveEncryptedVaultLocked:vault error:error];
}

- (nullable NSArray<NSString *> *)fileVaultAccountsForServiceLocked:(NSString *)service
                                                              error:(NSError * _Nullable * _Nullable)error {
    const char *cpath = [_fallbackFilePath fileSystemRepresentation];
    if (!cpath || cpath[0] == '\0') {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Invalid encrypted vault file path",
                                      errSecSuccess);
        }
        return nil;
    }
    struct stat st;
    if (lstat(cpath, &st) != 0) {
        if (errno == ENOENT) {
            return @[];
        }
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorIOFailure,
                                      @"Unable to stat encrypted secret vault",
                                      errSecSuccess);
        }
        return nil;
    }

    NSMutableDictionary<NSString *, NSMutableDictionary<NSString *, NSString *> *> *vault =
        [self loadEncryptedVaultLocked:error];
    if (!vault) {
        return nil;
    }
    NSDictionary<NSString *, NSString *> *svcDict = vault[service];
    if (!svcDict || svcDict.count == 0) {
        return @[];
    }
    return [svcDict.allKeys sortedArrayUsingSelector:@selector(compare:)];
}

/* =========================================================================
 * iOS Keychain Operations (SecItemAdd / CopyMatching / Update / Delete)
 * ========================================================================= */

- (OSStatus)keychainSetData:(NSData *)secretData forAccount:(NSString *)account service:(NSString *)service {
    NSDictionary *addQuery = @{
        (id)kSecClass          : (id)kSecClassGenericPassword,
        (id)kSecAttrService    : service,
        (id)kSecAttrAccount    : account,
        (id)kSecValueData      : secretData,
        (id)kSecAttrAccessible : (id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
    };
    OSStatus status = SecItemAdd((__bridge CFDictionaryRef)addQuery, NULL);
    if (status == errSecDuplicateItem) {
        NSDictionary *matchQuery = @{
            (id)kSecClass       : (id)kSecClassGenericPassword,
            (id)kSecAttrService : service,
            (id)kSecAttrAccount : account,
        };
        NSDictionary *updateAttrs = @{
            (id)kSecValueData      : secretData,
            (id)kSecAttrAccessible : (id)kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly,
        };
        status = SecItemUpdate((__bridge CFDictionaryRef)matchQuery, (__bridge CFDictionaryRef)updateAttrs);
    }
    return status;
}

- (OSStatus)keychainReadData:(NSData * _Nullable * _Nonnull)outData
                  forAccount:(NSString *)account
                     service:(NSString *)service {
    *outData = nil;
    NSDictionary *query = @{
        (id)kSecClass       : (id)kSecClassGenericPassword,
        (id)kSecAttrService : service,
        (id)kSecAttrAccount : account,
        (id)kSecReturnData  : @YES,
        (id)kSecMatchLimit  : (id)kSecMatchLimitOne,
    };
    CFTypeRef result = NULL;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
    if (status == errSecSuccess && result != NULL) {
        id obj = CFBridgingRelease(result);
        if ([obj isKindOfClass:[NSData class]]) {
            *outData = (NSData *)obj;
        }
    } else if (result != NULL) {
        CFRelease(result);
    }
    return status;
}

- (OSStatus)keychainDeleteAccount:(NSString *)account service:(NSString *)service {
    NSDictionary *query = @{
        (id)kSecClass       : (id)kSecClassGenericPassword,
        (id)kSecAttrService : service,
        (id)kSecAttrAccount : account,
    };
    OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query);
    return (status == errSecItemNotFound) ? errSecSuccess : status;
}

- (OSStatus)keychainDeleteAllForService:(NSString *)service {
    NSDictionary *query = @{
        (id)kSecClass       : (id)kSecClassGenericPassword,
        (id)kSecAttrService : service,
    };
    OSStatus status = SecItemDelete((__bridge CFDictionaryRef)query);
    return (status == errSecItemNotFound) ? errSecSuccess : status;
}

- (OSStatus)keychainListAccounts:(NSArray<NSString *> * _Nullable * _Nonnull)outAccounts
                      forService:(NSString *)service {
    *outAccounts = @[];
    NSDictionary *query = @{
        (id)kSecClass            : (id)kSecClassGenericPassword,
        (id)kSecAttrService      : service,
        (id)kSecReturnAttributes : @YES,
        (id)kSecMatchLimit       : (id)kSecMatchLimitAll,
    };
    CFTypeRef result = NULL;
    OSStatus status = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
    if (status == errSecItemNotFound) {
        if (result != NULL) {
            CFRelease(result);
        }
        return errSecSuccess;
    }
    if (status != errSecSuccess) {
        if (result != NULL) {
            CFRelease(result);
        }
        return status;
    }

    NSMutableArray<NSString *> *accounts = [NSMutableArray array];
    if (result != NULL) {
        id obj = CFBridgingRelease(result);
        if ([obj isKindOfClass:[NSArray class]]) {
            for (id item in (NSArray *)obj) {
                if ([item isKindOfClass:[NSDictionary class]]) {
                    id acct = ((NSDictionary *)item)[(id)kSecAttrAccount];
                    if ([acct isKindOfClass:[NSString class]]) {
                        [accounts addObject:(NSString *)acct];
                    }
                }
            }
        } else if ([obj isKindOfClass:[NSDictionary class]]) {
            id acct = ((NSDictionary *)obj)[(id)kSecAttrAccount];
            if ([acct isKindOfClass:[NSString class]]) {
                [accounts addObject:(NSString *)acct];
            }
        }
    }
    *outAccounts = [accounts sortedArrayUsingSelector:@selector(compare:)];
    return errSecSuccess;
}

/* =========================================================================
 * Public API: Scoped Set / Read / Delete / List
 * ========================================================================= */

- (BOOL)setData:(NSData *)secretData
     forAccount:(NSString *)account
        service:(nullable NSString *)service
          error:(NSError * _Nullable * _Nullable)error {
    if (account.length == 0 || !secretData) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key and secret data must be non-empty",
                                      errSecSuccess);
        }
        return NO;
    }

    NSString *svc = [self effectiveService:service];
    [_lock lock];

    BOOL ok = NO;
    if (_backendMode == K93SecretStoreBackendEncryptedFileOnly) {
        _usingEncryptedFileFallback = YES;
        ok = [self fileVaultSetDataLocked:secretData forAccount:account service:svc error:error];
    } else {
        OSStatus st = [self keychainSetData:secretData forAccount:account service:svc];
        if (st == errSecSuccess) {
            _usingEncryptedFileFallback = NO;
            /* Clean up any stale fallback copy so Keychain stays the single source of truth. */
            (void)[self fileVaultDeleteAccountLocked:account service:svc error:nil];
            ok = YES;
        } else if (_backendMode == K93SecretStoreBackendAuto && k93_is_keychain_unavailable(st)) {
            _usingEncryptedFileFallback = YES;
            ok = [self fileVaultSetDataLocked:secretData forAccount:account service:svc error:error];
        } else {
            if (error) {
                K93SecretStoreErrorCode code = k93_is_keychain_unavailable(st)
                    ? K93SecretStoreErrorKeychainUnavailable
                    : K93SecretStoreErrorKeychainFailure;
                *error = k93_secret_error(code, @"Keychain write failed", st);
            }
            ok = NO;
        }
    }

    [_lock unlock];
    return ok;
}

- (nullable NSData *)dataForAccount:(NSString *)account
                            service:(nullable NSString *)service
                              error:(NSError * _Nullable * _Nullable)error {
    if (account.length == 0) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key must be non-empty",
                                      errSecSuccess);
        }
        return nil;
    }

    NSString *svc = [self effectiveService:service];
    [_lock lock];

    NSData *result = nil;
    if (_backendMode == K93SecretStoreBackendEncryptedFileOnly) {
        _usingEncryptedFileFallback = YES;
        result = [self fileVaultDataForAccountLocked:account service:svc error:error];
    } else {
        NSData *kcData = nil;
        OSStatus st = [self keychainReadData:&kcData forAccount:account service:svc];
        if (st == errSecSuccess) {
            _usingEncryptedFileFallback = NO;
            result = kcData;
        } else if (st == errSecItemNotFound) {
            if (_backendMode == K93SecretStoreBackendAuto) {
                /* Check encrypted fallback in case item was stored while Keychain was unavailable. */
                NSError *fbErr = nil;
                result = [self fileVaultDataForAccountLocked:account service:svc error:&fbErr];
                if (!result && fbErr && error) {
                    *error = fbErr;
                }
            }
        } else if (_backendMode == K93SecretStoreBackendAuto && k93_is_keychain_unavailable(st)) {
            _usingEncryptedFileFallback = YES;
            result = [self fileVaultDataForAccountLocked:account service:svc error:error];
        } else {
            if (error) {
                K93SecretStoreErrorCode code = k93_is_keychain_unavailable(st)
                    ? K93SecretStoreErrorKeychainUnavailable
                    : K93SecretStoreErrorKeychainFailure;
                *error = k93_secret_error(code, @"Keychain read failed", st);
            }
        }
    }

    [_lock unlock];
    return result;
}

- (BOOL)setString:(NSString *)secret
       forAccount:(NSString *)account
          service:(nullable NSString *)service
            error:(NSError * _Nullable * _Nullable)error {
    if (account.length == 0 || !secret) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key and secret string must be non-nil",
                                      errSecSuccess);
        }
        return NO;
    }
    NSData *data = [secret dataUsingEncoding:NSUTF8StringEncoding];
    if (!data) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorEncodingFailure,
                                      @"Unable to encode secret string as UTF-8",
                                      errSecSuccess);
        }
        return NO;
    }
    return [self setData:data forAccount:account service:service error:error];
}

- (nullable NSString *)stringForAccount:(NSString *)account
                                service:(nullable NSString *)service
                                  error:(NSError * _Nullable * _Nullable)error {
    NSData *data = [self dataForAccount:account service:service error:error];
    if (!data) {
        return nil;
    }
    NSString *str = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (!str) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorEncodingFailure,
                                      @"Stored secret data is not valid UTF-8",
                                      errSecSuccess);
        }
        return nil;
    }
    return str;
}

- (BOOL)deleteSecretForAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error {
    if (account.length == 0) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key must be non-empty",
                                      errSecSuccess);
        }
        return NO;
    }

    NSString *svc = [self effectiveService:service];
    [_lock lock];

    BOOL ok = NO;
    if (_backendMode == K93SecretStoreBackendEncryptedFileOnly) {
        ok = [self fileVaultDeleteAccountLocked:account service:svc error:error];
    } else {
        OSStatus st = [self keychainDeleteAccount:account service:svc];
        if (st == errSecSuccess) {
            _usingEncryptedFileFallback = NO;
            if (_backendMode == K93SecretStoreBackendAuto) {
                ok = [self fileVaultDeleteAccountLocked:account service:svc error:error];
            } else {
                ok = YES;
            }
        } else if (_backendMode == K93SecretStoreBackendAuto && k93_is_keychain_unavailable(st)) {
            _usingEncryptedFileFallback = YES;
            ok = [self fileVaultDeleteAccountLocked:account service:svc error:error];
        } else {
            if (error) {
                K93SecretStoreErrorCode code = k93_is_keychain_unavailable(st)
                    ? K93SecretStoreErrorKeychainUnavailable
                    : K93SecretStoreErrorKeychainFailure;
                *error = k93_secret_error(code, @"Keychain delete failed", st);
            }
            ok = NO;
        }
    }

    [_lock unlock];
    return ok;
}

- (BOOL)deleteAllSecretsForService:(nullable NSString *)service
                             error:(NSError * _Nullable * _Nullable)error {
    NSString *svc = [self effectiveService:service];
    [_lock lock];

    BOOL ok = NO;
    if (_backendMode == K93SecretStoreBackendEncryptedFileOnly) {
        ok = [self fileVaultDeleteAllForServiceLocked:svc error:error];
    } else {
        OSStatus st = [self keychainDeleteAllForService:svc];
        if (st == errSecSuccess) {
            _usingEncryptedFileFallback = NO;
            if (_backendMode == K93SecretStoreBackendAuto) {
                ok = [self fileVaultDeleteAllForServiceLocked:svc error:error];
            } else {
                ok = YES;
            }
        } else if (_backendMode == K93SecretStoreBackendAuto && k93_is_keychain_unavailable(st)) {
            _usingEncryptedFileFallback = YES;
            ok = [self fileVaultDeleteAllForServiceLocked:svc error:error];
        } else {
            if (error) {
                K93SecretStoreErrorCode code = k93_is_keychain_unavailable(st)
                    ? K93SecretStoreErrorKeychainUnavailable
                    : K93SecretStoreErrorKeychainFailure;
                *error = k93_secret_error(code, @"Keychain service purge failed", st);
            }
            ok = NO;
        }
    }

    [_lock unlock];
    return ok;
}

- (BOOL)hasSecretForAccount:(NSString *)account service:(nullable NSString *)service {
    if (account.length == 0) {
        return NO;
    }
    @autoreleasepool {
        return ([self dataForAccount:account service:service error:nil] != nil);
    }
}

- (NSArray<NSString *> *)allAccountsForService:(nullable NSString *)service
                                         error:(NSError * _Nullable * _Nullable)error {
    NSString *svc = [self effectiveService:service];
    [_lock lock];

    NSMutableSet<NSString *> *merged = [NSMutableSet set];
    if (_backendMode == K93SecretStoreBackendEncryptedFileOnly) {
        NSArray<NSString *> *fileAccts = [self fileVaultAccountsForServiceLocked:svc error:error];
        if (fileAccts) {
            [merged addObjectsFromArray:fileAccts];
        }
    } else {
        NSArray<NSString *> *kcAccts = nil;
        OSStatus st = [self keychainListAccounts:&kcAccts forService:svc];
        if (st == errSecSuccess) {
            _usingEncryptedFileFallback = NO;
            if (kcAccts) {
                [merged addObjectsFromArray:kcAccts];
            }
            if (_backendMode == K93SecretStoreBackendAuto) {
                NSArray<NSString *> *fileAccts = [self fileVaultAccountsForServiceLocked:svc error:nil];
                if (fileAccts) {
                    [merged addObjectsFromArray:fileAccts];
                }
            }
        } else if (_backendMode == K93SecretStoreBackendAuto && k93_is_keychain_unavailable(st)) {
            _usingEncryptedFileFallback = YES;
            NSArray<NSString *> *fileAccts = [self fileVaultAccountsForServiceLocked:svc error:error];
            if (fileAccts) {
                [merged addObjectsFromArray:fileAccts];
            }
        } else {
            if (error) {
                K93SecretStoreErrorCode code = k93_is_keychain_unavailable(st)
                    ? K93SecretStoreErrorKeychainUnavailable
                    : K93SecretStoreErrorKeychainFailure;
                *error = k93_secret_error(code, @"Keychain account enumeration failed", st);
            }
        }
    }

    [_lock unlock];
    return [[merged allObjects] sortedArrayUsingSelector:@selector(compare:)];
}

/* =========================================================================
 * 1-Line Default-Service Convenience Wrappers
 * ========================================================================= */

- (BOOL)setString:(NSString *)secret forAccount:(NSString *)account error:(NSError * _Nullable * _Nullable)error {
    return [self setString:secret forAccount:account service:nil error:error];
}

- (nullable NSString *)stringForAccount:(NSString *)account error:(NSError * _Nullable * _Nullable)error {
    return [self stringForAccount:account service:nil error:error];
}

- (BOOL)setData:(NSData *)secretData forAccount:(NSString *)account error:(NSError * _Nullable * _Nullable)error {
    return [self setData:secretData forAccount:account service:nil error:error];
}

- (nullable NSData *)dataForAccount:(NSString *)account error:(NSError * _Nullable * _Nullable)error {
    return [self dataForAccount:account service:nil error:error];
}

- (BOOL)deleteSecretForAccount:(NSString *)account error:(NSError * _Nullable * _Nullable)error {
    return [self deleteSecretForAccount:account service:nil error:error];
}

- (BOOL)hasSecretForAccount:(NSString *)account {
    return [self hasSecretForAccount:account service:nil];
}

- (NSArray<NSString *> *)allAccounts:(NSError * _Nullable * _Nullable)error {
    return [self allAccountsForService:nil error:error];
}

/* =========================================================================
 * Plaintext -> SecretStore Migration Helpers
 * ========================================================================= */

- (BOOL)migratePlaintextSecret:(nullable NSString *)plaintextSecret
                    forAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error {
    if (account.length == 0) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key must be non-empty for migration",
                                      errSecSuccess);
        }
        return NO;
    }
    if (plaintextSecret.length == 0) {
        /* Nothing to migrate; leave any previously migrated secret intact. */
        return YES;
    }
    return [self setString:plaintextSecret forAccount:account service:service error:error];
}

- (nullable NSArray<NSString *> *)migratePlaintextSecrets:(NSDictionary<NSString *, NSString *> *)accountSecrets
                                                  service:(nullable NSString *)service
                                                    error:(NSError * _Nullable * _Nullable)error {
    if (![accountSecrets isKindOfClass:[NSDictionary class]]) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"accountSecrets must be a dictionary",
                                      errSecSuccess);
        }
        return nil;
    }

    NSMutableArray<NSString *> *stringKeys = [NSMutableArray arrayWithCapacity:accountSecrets.count];
    for (id keyObj in accountSecrets) {
        if ([keyObj isKindOfClass:[NSString class]]) {
            [stringKeys addObject:(NSString *)keyObj];
        }
    }
    NSArray<NSString *> *sortedKeys = [stringKeys sortedArrayUsingSelector:@selector(compare:)];
    NSMutableArray<NSString *> *migrated = [NSMutableArray arrayWithCapacity:sortedKeys.count];
    for (NSString *acct in sortedKeys) {
        id valObj = accountSecrets[acct];
        if (acct.length == 0 || ![valObj isKindOfClass:[NSString class]]) {
            continue;
        }
        NSString *secret = (NSString *)valObj;
        if (secret.length == 0) {
            continue;
        }
        if (![self setString:secret forAccount:acct service:service error:error]) {
            return nil;
        }
        [migrated addObject:acct];
    }
    return [migrated copy];
}

- (nullable NSString *)resolveOrMigratePlaintextSecret:(nullable NSString *)plaintextFallback
                                            forAccount:(NSString *)account
                                               service:(nullable NSString *)service
                                            didMigrate:(nullable BOOL *)didMigrate
                                                 error:(NSError * _Nullable * _Nullable)error {
    if (didMigrate) {
        *didMigrate = NO;
    }
    if (account.length == 0) {
        if (error) {
            *error = k93_secret_error(K93SecretStoreErrorInvalidArgument,
                                      @"Account key must be non-empty",
                                      errSecSuccess);
        }
        return nil;
    }
    if (plaintextFallback.length > 0) {
        if (![self setString:plaintextFallback forAccount:account service:service error:error]) {
            return nil;
        }
        if (didMigrate) {
            *didMigrate = YES;
        }
        return [plaintextFallback copy];
    }
    return [self stringForAccount:account service:service error:error];
}

/* =========================================================================
 * Class-Level 1-Line Shorthands
 * ========================================================================= */

+ (BOOL)setString:(NSString *)secret
       forAccount:(NSString *)account
          service:(nullable NSString *)service
            error:(NSError * _Nullable * _Nullable)error {
    return [[self sharedStore] setString:secret forAccount:account service:service error:error];
}

+ (nullable NSString *)stringForAccount:(NSString *)account
                                service:(nullable NSString *)service
                                  error:(NSError * _Nullable * _Nullable)error {
    return [[self sharedStore] stringForAccount:account service:service error:error];
}

+ (BOOL)deleteSecretForAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error {
    return [[self sharedStore] deleteSecretForAccount:account service:service error:error];
}

@end
