#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

FOUNDATION_EXPORT NSString * const K93SecretStoreErrorDomain;

typedef NS_ENUM(NSInteger, K93SecretStoreErrorCode) {
    K93SecretStoreErrorInvalidArgument     = 1,
    K93SecretStoreErrorKeychainUnavailable = 2,
    K93SecretStoreErrorKeychainFailure     = 3,
    K93SecretStoreErrorCryptoFailure       = 4,
    K93SecretStoreErrorIOFailure           = 5,
    K93SecretStoreErrorCorruptedVault      = 6,
    K93SecretStoreErrorEncodingFailure     = 7,
};

typedef NS_ENUM(NSInteger, K93SecretStoreBackend) {
    /* Try iOS Keychain first; automatically fall back to AES-256-GCM encrypted file on Keychain unavailable (-34018/-25291/etc.). */
    K93SecretStoreBackendAuto              = 0,
    /* Strictly use iOS Keychain (SecItem*) without encrypted file fallback. */
    K93SecretStoreBackendKeychainOnly      = 1,
    /* Strictly use AES-256-GCM encrypted file vault (0600, atomic writes, random 96-bit nonces). */
    K93SecretStoreBackendEncryptedFileOnly = 2,
};

/*
 * K93SecretStore: Thread-safe iOS 8.4.1 / armv7 secret storage wrapper.
 *
 * - Primary backend: iOS Keychain (SecItemAdd / SecItemCopyMatching / SecItemUpdate / SecItemDelete)
 *   scoped by service namespace & account key (kSecClassGenericPassword).
 * - Automatic fallback: AES-256-GCM encrypted file vault (0600 permissions, atomic writes,
 *   fresh random 96-bit nonce per write, zero plaintext secrets on disk, deterministic
 *   per-device/per-app key derivation via PBKDF2-HMAC-SHA256 + HKDF-SHA256).
 * - Zero UIKit dependency: safe in both GUI apps and headless jailbreak CLI / --self-test processes.
 */
@interface K93SecretStore : NSObject

@property (nonatomic, copy, readonly) NSString *defaultService;
@property (nonatomic, copy, readonly) NSString *fallbackFilePath;
@property (nonatomic, assign, readonly) K93SecretStoreBackend backendMode;
@property (nonatomic, assign, readonly) BOOL usingEncryptedFileFallback;

/* Shared singleton scoped to the app's bundle identifier (or "org.olekkut.k93appliancekit"). */
+ (instancetype)sharedStore;

- (instancetype)init;
- (instancetype)initWithService:(NSString *)service;
- (instancetype)initWithService:(NSString *)service
                    backendMode:(K93SecretStoreBackend)backendMode
               fallbackFilePath:(nullable NSString *)fallbackFilePath;
- (instancetype)initWithService:(NSString *)service
                    backendMode:(K93SecretStoreBackend)backendMode
               fallbackFilePath:(nullable NSString *)fallbackFilePath
              masterKeyMaterial:(nullable NSData *)masterKeyMaterial NS_DESIGNATED_INITIALIZER;

/* --- 1-Line Convenience API (uses defaultService) --- */
- (BOOL)setString:(NSString *)secret
       forAccount:(NSString *)account
            error:(NSError * _Nullable * _Nullable)error;
- (nullable NSString *)stringForAccount:(NSString *)account
                                  error:(NSError * _Nullable * _Nullable)error;

- (BOOL)setData:(NSData *)secretData
     forAccount:(NSString *)account
          error:(NSError * _Nullable * _Nullable)error;
- (nullable NSData *)dataForAccount:(NSString *)account
                              error:(NSError * _Nullable * _Nullable)error;

- (BOOL)deleteSecretForAccount:(NSString *)account
                         error:(NSError * _Nullable * _Nullable)error;
- (BOOL)hasSecretForAccount:(NSString *)account;
- (NSArray<NSString *> *)allAccounts:(NSError * _Nullable * _Nullable)error;

/* --- Explicit Service / Namespace Scoped API --- */
- (BOOL)setString:(NSString *)secret
       forAccount:(NSString *)account
          service:(nullable NSString *)service
            error:(NSError * _Nullable * _Nullable)error;
- (nullable NSString *)stringForAccount:(NSString *)account
                                service:(nullable NSString *)service
                                  error:(NSError * _Nullable * _Nullable)error;

- (BOOL)setData:(NSData *)secretData
     forAccount:(NSString *)account
        service:(nullable NSString *)service
          error:(NSError * _Nullable * _Nullable)error;
- (nullable NSData *)dataForAccount:(NSString *)account
                            service:(nullable NSString *)service
                              error:(NSError * _Nullable * _Nullable)error;

- (BOOL)deleteSecretForAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error;
- (BOOL)deleteAllSecretsForService:(nullable NSString *)service
                             error:(NSError * _Nullable * _Nullable)error;
- (BOOL)hasSecretForAccount:(NSString *)account
                    service:(nullable NSString *)service;
- (NSArray<NSString *> *)allAccountsForService:(nullable NSString *)service
                                         error:(NSError * _Nullable * _Nullable)error;

/* --- Plaintext -> SecretStore Migration Helpers --- */

/*
 * Migrates a single plaintext secret into K93SecretStore without losing existing user data:
 * - If plaintextSecret is non-empty, stores it for (service, account) and returns YES.
 * - If plaintextSecret is nil or empty, leaves any already-migrated secret intact and returns YES.
 * Callers should scrub the plaintext field in JSON/plist ONLY after this returns YES.
 */
- (BOOL)migratePlaintextSecret:(nullable NSString *)plaintextSecret
                    forAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error;

/*
 * Batch-migrates { accountKey : plaintextSecretString } into K93SecretStore.
 * Skips empty/non-string entries cleanly without overwriting already-stored secrets.
 * Returns the array of account keys successfully stored/migrated, or nil on fatal error.
 */
- (nullable NSArray<NSString *> *)migratePlaintextSecrets:(NSDictionary<NSString *, NSString *> *)accountSecrets
                                                  service:(nullable NSString *)service
                                                    error:(NSError * _Nullable * _Nullable)error;

/*
 * Resolve-or-migrate helper:
 * - If plaintextFallback is non-empty, stores it in K93SecretStore, sets *didMigrate = YES
 *   (if non-NULL), and returns plaintextFallback.
 * - Otherwise looks up and returns any previously migrated secret from K93SecretStore (or nil).
 */
- (nullable NSString *)resolveOrMigratePlaintextSecret:(nullable NSString *)plaintextFallback
                                            forAccount:(NSString *)account
                                               service:(nullable NSString *)service
                                            didMigrate:(nullable BOOL *)didMigrate
                                                 error:(NSError * _Nullable * _Nullable)error;

/* --- Class-Level 1-Line Shorthands (delegating to +sharedStore) --- */
+ (BOOL)setString:(NSString *)secret
       forAccount:(NSString *)account
          service:(nullable NSString *)service
            error:(NSError * _Nullable * _Nullable)error;
+ (nullable NSString *)stringForAccount:(NSString *)account
                                service:(nullable NSString *)service
                                  error:(NSError * _Nullable * _Nullable)error;
+ (BOOL)deleteSecretForAccount:(NSString *)account
                       service:(nullable NSString *)service
                         error:(NSError * _Nullable * _Nullable)error;

@end

NS_ASSUME_NONNULL_END
