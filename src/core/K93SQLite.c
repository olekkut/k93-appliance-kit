#ifndef __APPLE__
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "core/K93SQLite.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* =========================================================================
 * SQLite Appliance Helpers
 * ========================================================================= */

static int k93_sqlite_exec_simple(sqlite3 *db, const char *sql) {
    char *errmsg = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &errmsg);
    if (errmsg) {
        sqlite3_free(errmsg);
    }
    return rc;
}

int k93_sqlite_open_appliance_db(const char *path, int cache_kib, sqlite3 **out_db) {
    if (!path || path[0] == '\0' || !out_db) {
        return SQLITE_MISUSE;
    }
    *out_db = NULL;

    if (cache_kib <= 0) {
        cache_kib = 2048;
    } else if (cache_kib > 65536) {
        cache_kib = 65536;
    }

    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
    if (rc != SQLITE_OK) {
        if (db) {
            sqlite3_close(db);
        }
        return rc;
    }

    (void)sqlite3_busy_timeout(db, 5000);

    static const char * const pragmas[] = {
        "PRAGMA journal_mode=WAL;",
        "PRAGMA synchronous=NORMAL;",
        "PRAGMA temp_store=MEMORY;",
        "PRAGMA foreign_keys=ON;"
    };

    for (size_t i = 0; i < sizeof(pragmas) / sizeof(pragmas[0]); i++) {
        rc = k93_sqlite_exec_simple(db, pragmas[i]);
        if (rc != SQLITE_OK) {
            sqlite3_close(db);
            return rc;
        }
    }

    char cache_sql[64];
    int n = snprintf(cache_sql, sizeof(cache_sql), "PRAGMA cache_size=-%d;", cache_kib);
    if (n <= 0 || (size_t)n >= sizeof(cache_sql)) {
        sqlite3_close(db);
        return SQLITE_INTERNAL;
    }
    rc = k93_sqlite_exec_simple(db, cache_sql);
    if (rc != SQLITE_OK) {
        sqlite3_close(db);
        return rc;
    }

    *out_db = db;
    return SQLITE_OK;
}

int k93_sqlite_user_version(sqlite3 *db, int *out_version) {
    if (!db || !out_version) {
        return SQLITE_MISUSE;
    }
    *out_version = 0;

    sqlite3_stmt *stmt = NULL;
    int rc = sqlite3_prepare_v2(db, "PRAGMA user_version;", -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        return rc;
    }
    rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) {
        *out_version = sqlite3_column_int(stmt, 0);
        rc = SQLITE_OK;
    } else if (rc == SQLITE_DONE) {
        *out_version = 0;
        rc = SQLITE_OK;
    }
    sqlite3_finalize(stmt);
    return rc;
}

int k93_sqlite_migrate(sqlite3 *db, const K93SQLiteMigration *migrations, size_t count) {
    if (!db || (count > 0 && !migrations)) {
        return SQLITE_MISUSE;
    }

    int cur_ver = 0;
    int rc = k93_sqlite_user_version(db, &cur_ver);
    if (rc != SQLITE_OK) {
        return rc;
    }

    /* Pre-validate entire migration table before executing any migration. */
    for (size_t i = 0; i < count; i++) {
        if (migrations[i].version <= 0) {
            return SQLITE_MISUSE;
        }
        if (i > 0u && migrations[i].version <= migrations[i - 1u].version) {
            return SQLITE_MISUSE;
        }
        if (migrations[i].version > cur_ver && !migrations[i].sql) {
            return SQLITE_MISUSE;
        }
    }

    for (size_t i = 0; i < count; i++) {
        if (migrations[i].version <= cur_ver) {
            continue;
        }

        rc = k93_sqlite_exec_simple(db, "BEGIN IMMEDIATE;");
        if (rc != SQLITE_OK) {
            return rc;
        }

        rc = k93_sqlite_exec_simple(db, migrations[i].sql);
        if (rc != SQLITE_OK) {
            (void)k93_sqlite_exec_simple(db, "ROLLBACK;");
            return rc;
        }

        char ver_sql[64];
        int n = snprintf(ver_sql, sizeof(ver_sql), "PRAGMA user_version=%d;", migrations[i].version);
        if (n <= 0 || (size_t)n >= sizeof(ver_sql)) {
            (void)k93_sqlite_exec_simple(db, "ROLLBACK;");
            return SQLITE_INTERNAL;
        }
        rc = k93_sqlite_exec_simple(db, ver_sql);
        if (rc != SQLITE_OK) {
            (void)k93_sqlite_exec_simple(db, "ROLLBACK;");
            return rc;
        }

        rc = k93_sqlite_exec_simple(db, "COMMIT;");
        if (rc != SQLITE_OK) {
            (void)k93_sqlite_exec_simple(db, "ROLLBACK;");
            return rc;
        }

        cur_ver = migrations[i].version;
    }

    return SQLITE_OK;
}

void k93_sqlite_release_memory(sqlite3 *db) {
    if (db) {
        (void)sqlite3_db_release_memory(db);
    }
    (void)sqlite3_release_memory(INT_MAX);
}

/* =========================================================================
 * UTF-8 Diacritic / Case Folding for FTS4
 * ========================================================================= */

static size_t k93_utf8_decode_next(const unsigned char *s, uint32_t *out_cp) {
    unsigned char c0 = s[0];
    if (c0 < 0x80u) {
        *out_cp = c0;
        return 1u;
    }
    if ((c0 & 0xE0u) == 0xC0u) {
        unsigned char c1 = s[1];
        if ((c1 & 0xC0u) == 0x80u) {
            uint32_t cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(c1 & 0x3Fu);
            if (cp >= 0x80u) {
                *out_cp = cp;
                return 2u;
            }
        }
        *out_cp = 0xFFFDu;
        return 1u;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        unsigned char c1 = s[1];
        if ((c1 & 0xC0u) == 0x80u) {
            unsigned char c2 = s[2];
            if ((c2 & 0xC0u) == 0x80u) {
                uint32_t cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                              ((uint32_t)(c1 & 0x3Fu) << 6) |
                              (uint32_t)(c2 & 0x3Fu);
                if (cp >= 0x800u && !(cp >= 0xD800u && cp <= 0xDFFFu)) {
                    *out_cp = cp;
                    return 3u;
                }
            }
        }
        *out_cp = 0xFFFDu;
        return 1u;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        unsigned char c1 = s[1];
        if ((c1 & 0xC0u) == 0x80u) {
            unsigned char c2 = s[2];
            if ((c2 & 0xC0u) == 0x80u) {
                unsigned char c3 = s[3];
                if ((c3 & 0xC0u) == 0x80u) {
                    uint32_t cp = ((uint32_t)(c0 & 0x07u) << 18) |
                                  ((uint32_t)(c1 & 0x3Fu) << 12) |
                                  ((uint32_t)(c2 & 0x3Fu) << 6) |
                                  (uint32_t)(c3 & 0x3Fu);
                    if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                        *out_cp = cp;
                        return 4u;
                    }
                }
            }
        }
        *out_cp = 0xFFFDu;
        return 1u;
    }
    *out_cp = 0xFFFDu;
    return 1u;
}

static size_t k93_utf8_encode_cp(uint32_t cp, char *dst, size_t avail) {
    if (cp < 0x80u) {
        if (avail < 1u) return 0;
        dst[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        if (avail < 2u) return 0;
        dst[0] = (char)(0xC0u | (cp >> 6));
        dst[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        if (avail < 3u) return 0;
        dst[0] = (char)(0xE0u | (cp >> 12));
        dst[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    if (cp <= 0x10FFFFu) {
        if (avail < 4u) return 0;
        dst[0] = (char)(0xF0u | (cp >> 18));
        dst[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        dst[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        dst[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4u;
    }
    return 0;
}

/* Fold Latin-1 (U+00C0..U+00FF) and Latin Extended-A (U+0100..U+017F) to lowercase ASCII. */
static const char *k93_fold_latin_cp(uint32_t cp) {
    /* Latin-1 Supplement U+00C0..U+00FF */
    static const char * const latin1[64] = {
        "a", "a", "a", "a", "a", "a", "ae", "c",  /* C0..C7 */
        "e", "e", "e", "e", "i", "i", "i",  "i",  /* C8..CF */
        "d", "n", "o", "o", "o", "o", "o",  NULL, /* D0..D7 */
        "o", "u", "u", "u", "u", "y", "th", "ss", /* D8..DF */
        "a", "a", "a", "a", "a", "a", "ae", "c",  /* E0..E7 */
        "e", "e", "e", "e", "i", "i", "i",  "i",  /* E8..EF */
        "d", "n", "o", "o", "o", "o", "o",  NULL, /* F0..F7 */
        "o", "u", "u", "u", "u", "y", "th", "y"   /* F8..FF */
    };
    /* Latin Extended-A U+0100..U+017F */
    static const char * const latin_ext_a[128] = {
        "a", "a", "a", "a", "a", "a", "c", "c",   /* 0100..0107 */
        "c", "c", "c", "c", "c", "c", "d", "d",   /* 0108..010F */
        "d", "d", "e", "e", "e", "e", "e", "e",   /* 0110..0117 */
        "e", "e", "e", "e", "g", "g", "g", "g",   /* 0118..011F */
        "g", "g", "g", "g", "h", "h", "h", "h",   /* 0120..0127 */
        "i", "i", "i", "i", "i", "i", "i", "i",   /* 0128..012F */
        "i", "i", "ij","ij","j", "j", "k", "k",   /* 0130..0137 */
        "k", "l", "l", "l", "l", "l", "l", "l",   /* 0138..013F */
        "l", "l", "l", "n", "n", "n", "n", "n",   /* 0140..0147 */
        "n", "n", "n", "n", "o", "o", "o", "o",   /* 0148..014F */
        "o", "o", "oe","oe","r", "r", "r", "r",   /* 0150..0157 */
        "r", "r", "s", "s", "s", "s", "s", "s",   /* 0158..015F */
        "s", "s", "t", "t", "t", "t", "t", "t",   /* 0160..0167 */
        "u", "u", "u", "u", "u", "u", "u", "u",   /* 0168..016F */
        "u", "u", "u", "u", "w", "w", "y", "y",   /* 0170..0177 */
        "y", "z", "z", "z", "z", "z", "z", "s"    /* 0178..017F */
    };

    if (cp >= 0x00C0u && cp <= 0x00FFu) {
        return latin1[cp - 0x00C0u];
    }
    if (cp >= 0x0100u && cp <= 0x017Fu) {
        return latin_ext_a[cp - 0x0100u];
    }
    return NULL;
}

size_t k93_utf8_fold_ascii(const char *in, char *out, size_t out_cap) {
    if (!out || out_cap == 0) {
        return 0;
    }
    if (!in) {
        out[0] = '\0';
        return 0;
    }

    size_t max_write = out_cap - 1u;
    size_t wpos = 0;
    const unsigned char *p = (const unsigned char *)in;

    while (*p != '\0' && wpos < max_write) {
        uint32_t cp = 0;
        size_t adv = k93_utf8_decode_next(p, &cp);
        p += adv;

        /* Strip Unicode Combining Diacritical Marks (NFD support). */
        if (cp >= 0x0300u && cp <= 0x036Fu) {
            continue;
        }

        if (cp >= 'A' && cp <= 'Z') {
            out[wpos++] = (char)(cp + ('a' - 'A'));
            continue;
        }

        const char *folded = k93_fold_latin_cp(cp);
        if (folded) {
            size_t flen = strlen(folded);
            if (flen > max_write - wpos) {
                break;
            }
            memcpy(out + wpos, folded, flen);
            wpos += flen;
            continue;
        }

        /* Fold Cyrillic uppercase to lowercase (and normalize Yo/yo to ye for search). */
        if (cp >= 0x0410u && cp <= 0x042Fu) {
            cp += 0x20u;
        } else if (cp == 0x0401u || cp == 0x0451u) {
            cp = 0x0435u;
        } else if (cp >= 0x0400u && cp <= 0x040Fu) {
            cp += 0x50u;
        } else if (cp == 0x0490u) {
            cp = 0x0491u;
        }

        size_t enc = k93_utf8_encode_cp(cp, out + wpos, max_write - wpos);
        if (enc == 0) {
            break;
        }
        wpos += enc;
    }

    out[wpos] = '\0';
    return wpos;
}

/* =========================================================================
 * Crash-Safe Atomic File Writer
 * ========================================================================= */

static unsigned long k93_atomic_seq = 0;

static void k93_fsync_parent_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    char dir_stack[256];
    char *dir_heap = NULL;
    const char *dir_path = ".";

    if (slash) {
        size_t dlen = (size_t)(slash - path);
        if (dlen == 0) {
            dir_path = "/";
        } else if (dlen < sizeof(dir_stack)) {
            memcpy(dir_stack, path, dlen);
            dir_stack[dlen] = '\0';
            dir_path = dir_stack;
        } else {
            dir_heap = (char *)malloc(dlen + 1u);
            if (!dir_heap) {
                return;
            }
            memcpy(dir_heap, path, dlen);
            dir_heap[dlen] = '\0';
            dir_path = dir_heap;
        }
    }

    int dir_flags = O_RDONLY;
#ifdef O_CLOEXEC
    dir_flags |= O_CLOEXEC;
#endif
    int dfd = open(dir_path, dir_flags);
    if (dfd >= 0) {
        (void)fsync(dfd);
        (void)close(dfd);
    }
    free(dir_heap);
}

int k93_atomic_write_file(const char *path, const void *data, size_t len) {
    if (!path || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    if (len > 0 && !data) {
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
        unsigned long seq = __sync_add_and_fetch(&k93_atomic_seq, 1UL);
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
        int saved = errno;
        free(tmp_path);
        errno = saved;
        return -1;
    }

    const uint8_t *src = (const uint8_t *)data;
    size_t written = 0;
    while (written < len) {
        size_t chunk = len - written;
        if (chunk > (1u << 24)) {
            chunk = (1u << 24);
        }
        ssize_t w = write(fd, src + written, chunk);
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

    while (fsync(fd) < 0) {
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

    if (close(fd) < 0) {
        int saved = errno;
        (void)unlink(tmp_path);
        free(tmp_path);
        errno = saved;
        return -1;
    }

    if (rename(tmp_path, path) < 0) {
        int saved = errno;
        (void)unlink(tmp_path);
        free(tmp_path);
        errno = saved;
        return -1;
    }

    free(tmp_path);
    k93_fsync_parent_dir(path);
    return 0;
}
