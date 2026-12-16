#ifndef K93_SQLITE_H
#define K93_SQLITE_H

#include <stddef.h>
#include <stdint.h>

#if defined(__APPLE__)
#include <sqlite3.h>
#define K93_SQLITE_HAS_SYSTEM_HEADER 1
#elif defined(__has_include)
#if __has_include(<sqlite3.h>)
#include <sqlite3.h>
#define K93_SQLITE_HAS_SYSTEM_HEADER 1
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef K93_SQLITE_HAS_SYSTEM_HEADER
/* Minimal ABI-compatible SQLite3 subset for Linux hosts that provide
 * libsqlite3.so.0 without libsqlite3-dev headers installed. */
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
typedef long long sqlite3_int64;
typedef void (*sqlite3_destructor_type)(void *);

#define SQLITE_STATIC    ((sqlite3_destructor_type)0)
#define SQLITE_TRANSIENT ((sqlite3_destructor_type)-1)

#define SQLITE_OK         0
#define SQLITE_ERROR      1
#define SQLITE_INTERNAL   2
#define SQLITE_BUSY       5
#define SQLITE_LOCKED     6
#define SQLITE_NOMEM      7
#define SQLITE_CORRUPT   11
#define SQLITE_CANTOPEN  14
#define SQLITE_MISUSE    21
#define SQLITE_ROW      100
#define SQLITE_DONE     101

#define SQLITE_OPEN_READONLY   0x00000001
#define SQLITE_OPEN_READWRITE  0x00000002
#define SQLITE_OPEN_CREATE     0x00000004

int sqlite3_open(const char *filename, sqlite3 **ppDb);
int sqlite3_open_v2(const char *filename, sqlite3 **ppDb, int flags, const char *zVfs);
int sqlite3_close(sqlite3 *db);
int sqlite3_exec(sqlite3 *db, const char *sql,
                 int (*callback)(void *, int, char **, char **),
                 void *arg, char **errmsg);
void sqlite3_free(void *ptr);
int sqlite3_errcode(sqlite3 *db);
const char *sqlite3_errmsg(sqlite3 *db);
int sqlite3_prepare_v2(sqlite3 *db, const char *zSql, int nByte,
                       sqlite3_stmt **ppStmt, const char **pzTail);
int sqlite3_reset(sqlite3_stmt *pStmt);
int sqlite3_bind_int(sqlite3_stmt *pStmt, int idx, int val);
int sqlite3_bind_int64(sqlite3_stmt *pStmt, int idx, sqlite3_int64 val);
int sqlite3_bind_double(sqlite3_stmt *pStmt, int idx, double val);
int sqlite3_bind_text(sqlite3_stmt *pStmt, int idx, const char *val, int nBytes,
                      sqlite3_destructor_type destructor);
int sqlite3_step(sqlite3_stmt *pStmt);
int sqlite3_changes(sqlite3 *db);
int sqlite3_column_int(sqlite3_stmt *pStmt, int iCol);
sqlite3_int64 sqlite3_column_int64(sqlite3_stmt *pStmt, int iCol);
double sqlite3_column_double(sqlite3_stmt *pStmt, int iCol);
const unsigned char *sqlite3_column_text(sqlite3_stmt *pStmt, int iCol);
int sqlite3_finalize(sqlite3_stmt *pStmt);
int sqlite3_busy_timeout(sqlite3 *db, int ms);
int sqlite3_db_release_memory(sqlite3 *db);
int sqlite3_release_memory(int n);
#endif /* K93_SQLITE_HAS_SYSTEM_HEADER */

typedef struct K93SQLiteMigration {
    int         version;
    const char *sql;
} K93SQLiteMigration;

/*
 * Open an appliance SQLite database with 512 MB RAM-safe PRAGMAs:
 *   PRAGMA journal_mode = WAL;
 *   PRAGMA synchronous = NORMAL;
 *   PRAGMA temp_store = MEMORY;
 *   PRAGMA cache_size = -cache_kib; (defaults to 2048 KiB if <= 0)
 *   PRAGMA foreign_keys = ON;
 * Returns SQLITE_OK (0) on success, or a SQLite error code on failure.
 */
int    k93_sqlite_open_appliance_db(const char *path, int cache_kib, sqlite3 **out_db);

/* Query current PRAGMA user_version. Returns SQLITE_OK (0) on success. */
int    k93_sqlite_user_version(sqlite3 *db, int *out_version);

/*
 * Atomically run pending schema migrations whose `version > current_user_version`.
 * Each migration runs inside an immediate transaction and updates PRAGMA user_version.
 * Returns SQLITE_OK (0) on success, or a SQLite error code (with transaction rolled back).
 */
int    k93_sqlite_migrate(sqlite3 *db, const K93SQLiteMigration *migrations, size_t count);

/* Release SQLite page cache and global allocator scratch memory. */
void   k93_sqlite_release_memory(sqlite3 *db);

/*
 * Fold UTF-8 text to lowercase ASCII-normalized form (strips Latin diacritics and
 * normalizes ASCII/Latin-1/Latin Extended-A casing) for FTS4 instant search indexing.
 * Always NUL-terminates `out` when `out_cap > 0`. Returns bytes written excluding NUL.
 */
size_t k93_utf8_fold_ascii(const char *in, char *out, size_t out_cap);

/*
 * Crash-safe atomic file writer:
 *   write to <path>.tmp.<pid>.<seq> -> fsync -> close -> atomic rename -> best-effort dir fsync.
 * Returns 0 on success, -1 on failure (temporary file is unlinked on error).
 */
int    k93_atomic_write_file(const char *path, const void *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* K93_SQLITE_H */
