#ifndef K93_CA_BUNDLE_H
#define K93_CA_BUNDLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Default Mozilla CA bundle download URL ("Immortal App" TLS future-proofing). */
#define K93_CA_MOZILLA_BUNDLE_URL "https://curl.se/ca/cacert.pem"

/* Maximum accepted PEM CA bundle file size (4 MiB). */
#define K93_CA_MAX_PEM_BYTES (4u * 1024u * 1024u)

/* Maximum number of extra *.pem files scanned in a certs directory. */
#define K93_CA_MAX_EXTRA_FILES 32u

/* Maximum filename length for a *.pem file inside certs_dir. */
#define K93_CA_MAX_FILENAME_LEN 64u

/*
 * Embedded Mozilla Root CA bundle (verified PEM roots).
 * Each entry in k93_mozilla_ca_certs is a NUL-terminated PEM certificate string so
 * callers can parse cert-by-cert with mbedtls_x509_crt_parse and safely skip any
 * certificate using an algorithm disabled in the embedded TLS build.
 */
extern const char * const k93_mozilla_ca_certs[];
extern const size_t k93_mozilla_ca_cert_count;

typedef enum {
    K93_CA_OK                 = 0,
    K93_CA_ERR_INVALID_ARG    = -1,
    K93_CA_ERR_EMPTY          = -2,
    K93_CA_ERR_TOO_LARGE      = -3,
    K93_CA_ERR_NO_CERTS       = -4,
    K93_CA_ERR_MALFORMED_PEM  = -5,
    K93_CA_ERR_INVALID_BASE64 = -6,
    K93_CA_ERR_INVALID_DER    = -7,
    K93_CA_ERR_IO             = -8,
    K93_CA_ERR_OOM            = -9
} K93CAStatus;

typedef enum {
    K93_CA_SOURCE_BUNDLED            = 0,
    K93_CA_SOURCE_BUNDLED_PLUS_EXTRA = 1,
    K93_CA_SOURCE_USER_UPDATED       = 2
} K93CASourceKind;

typedef struct {
    size_t cert_count;       /* Number of valid X.509 PEM certificates found */
    size_t min_der_bytes;    /* Smallest decoded DER certificate size */
    size_t max_der_bytes;    /* Largest decoded DER certificate size */
    size_t total_pem_bytes;  /* Input length validated */
    K93CAStatus status;      /* K93_CA_OK (0) on success, negative on failure */
    char error_message[128]; /* NUL-terminated diagnostic message */
} K93CABundleInfo;

typedef struct {
    K93CASourceKind source;
    size_t cert_count;
    size_t bundled_cert_count;
    size_t extra_cert_count;
    size_t extra_file_count;
    size_t total_pem_bytes;
    bool has_user_bundle;
    int64_t last_updated_epoch;
    char certs_dir[512];
    char user_bundle_path[512];
    char extra_files[K93_CA_MAX_EXTRA_FILES][K93_CA_MAX_FILENAME_LEN + 4u];
} K93CADirMetadata;

/*
 * Pure C99 PEM certificate bundle validator (zero UIKit/Foundation/MbedTLS deps).
 * Verifies every CERTIFICATE PEM block in `data[0..len)`:
 *   - Rejects NULL, empty, oversized (> 4 MiB), embedded NUL/binary payloads,
 *     HTML/XML error pages with no PEM certs, stray END markers, nested/unclosed
 *     BEGIN markers, invalid base64 characters/padding/quantum, and decoded DER
 *     payloads that are not a structurally valid ASN.1 X.509 DER SEQUENCE.
 *   - Allows standard PEM comment/header lines outside certificate blocks.
 * Returns K93_CA_OK (0) on success, or a negative K93CAStatus error code.
 */
int k93_ca_validate_pem(const uint8_t *data, size_t len, K93CABundleInfo *out);

/*
 * Callback invoked for each PEM certificate block extracted by k93_ca_foreach_pem_cert.
 * `pem_cert` is a NUL-terminated buffer valid for the duration of the callback.
 * Return 0 to continue iteration, or non-zero to stop early.
 */
typedef int (*k93_ca_pem_iter_cb)(const char *pem_cert, size_t pem_len, void *user_ctx);

/*
 * Iterates through PEM certificate blocks in `data[0..len)`, calling `cb` with each
 * NUL-terminated PEM certificate string. Returns the number of certificates passed to
 * `cb`, or -1 on invalid arguments or malformed PEM structure.
 */
int k93_ca_foreach_pem_cert(const uint8_t *data,
                            size_t len,
                            k93_ca_pem_iter_cb cb,
                            void *user_ctx);

/*
 * Checks whether `name` is a safe single-component *.pem filename (no slashes,
 * no leading dot, no '..', ASCII alphanumerics + '.', '_', '-').
 */
bool k93_ca_is_safe_pem_filename(const char *name);

/*
 * Inspects a parameterized `certs_dir` (may be NULL or empty to report bundled roots):
 *   - Checks `<certs_dir>/cacert.pem` as a validated full user override.
 *   - Falls back to compiled-in Mozilla CA roots if no valid `cacert.pem` exists.
 *   - Scans additional validated extra .pem files in certs_dir (excluding `cacert.pem`).
 * Populates `out_meta` with source kind, cert counts, total PEM bytes, and mtime.
 * Returns K93_CA_OK (0) on success or negative K93CAStatus on invalid args.
 */
int k93_ca_inspect_dir(const char *certs_dir, K93CADirMetadata *out_meta);

/*
 * Iterates every certificate in the effective trust store for `certs_dir`
 * (user override `<certs_dir>/cacert.pem` OR bundled Mozilla roots, plus all
 * valid extra .pem files in certs_dir). Optionally fills `out_meta`.
 * Returns K93_CA_OK on success or negative K93CAStatus on failure.
 */
int k93_ca_foreach_effective_cert(const char *certs_dir,
                                  k93_ca_pem_iter_cb cb,
                                  void *user_ctx,
                                  K93CADirMetadata *out_meta);

/*
 * Loads the complete effective PEM trust store for `certs_dir` into a single
 * NUL-terminated heap buffer `*out_pem` of length `*out_len` (excluding NUL).
 * Caller must release `*out_pem` with free(). Optionally fills `out_meta`.
 * Returns K93_CA_OK on success or negative K93CAStatus on error.
 */
int k93_ca_load_bundle_pem(const char *certs_dir,
                           uint8_t **out_pem,
                           size_t *out_len,
                           K93CADirMetadata *out_meta);

#ifdef __cplusplus
}
#endif

#endif /* K93_CA_BUNDLE_H */
