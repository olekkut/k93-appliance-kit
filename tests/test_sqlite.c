#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/K93SQLite.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { \
        g_pass++; \
    } else { \
        g_fail++; \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
    } \
} while (0)

static int query_pragma_int(sqlite3 *db, const char *sql, int *out_val) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        *out_val = sqlite3_column_int(stmt, 0);
        rc = 0;
    }
    sqlite3_finalize(stmt);
    return rc;
}

static int query_pragma_text(sqlite3 *db, const char *sql, char *buf, size_t cap) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char *txt = sqlite3_column_text(stmt, 0);
        if (txt) {
            snprintf(buf, cap, "%s", (const char *)txt);
            rc = 0;
        }
    }
    sqlite3_finalize(stmt);
    return rc;
}

static void cleanup_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
}

static void test_sqlite_pragmas_and_migrations(const char *tmp_dir) {
    char db_path[512];
    snprintf(db_path, sizeof(db_path), "%s/appliance.sqlite", tmp_dir);

    sqlite3 *db = NULL;
    CHECK(k93_sqlite_open_appliance_db(db_path, 1024, &db) == SQLITE_OK && db != NULL, "open appliance db");

    char jmode[32] = {0};
    int fk = 0, cache_sz = 0, temp_st = 0;
    CHECK(query_pragma_text(db, "PRAGMA journal_mode;", jmode, sizeof(jmode)) == 0, "query journal_mode");
    CHECK(strcmp(jmode, "wal") == 0 || strcmp(jmode, "WAL") == 0, "journal_mode is WAL");
    CHECK(query_pragma_int(db, "PRAGMA foreign_keys;", &fk) == 0 && fk == 1, "foreign_keys is ON");
    CHECK(query_pragma_int(db, "PRAGMA cache_size;", &cache_sz) == 0 && cache_sz == -1024, "cache_size is -1024 KiB");
    CHECK(query_pragma_int(db, "PRAGMA temp_store;", &temp_st) == 0 && temp_st == 2, "temp_store is MEMORY");

    int ver = -1;
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 0, "initial user_version == 0");

    const K93SQLiteMigration migs[2] = {
        { 1, "CREATE TABLE kv (k TEXT PRIMARY KEY, v TEXT NOT NULL);"
             "INSERT INTO kv(k, v) VALUES ('kit', 'v1');" },
        { 2, "CREATE TABLE logs (id INTEGER PRIMARY KEY, body TEXT);"
             "INSERT INTO logs(body) VALUES ('migrated');" }
    };
    CHECK(k93_sqlite_migrate(db, migs, 2) == SQLITE_OK, "run migrations v1..v2");
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 2, "user_version == 2 after migrate");

    /* Idempotent re-run */
    CHECK(k93_sqlite_migrate(db, migs, 2) == SQLITE_OK, "re-run migrations idempotently");
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 2, "user_version remains 2");

    /* Failing v3 migration must roll back cleanly */
    const K93SQLiteMigration bad_mig[1] = {
        { 3, "CREATE TABLE should_rollback (id INTEGER PRIMARY KEY); INVALID SQL SYNTAX HERE;" }
    };
    CHECK(k93_sqlite_migrate(db, bad_mig, 1) != SQLITE_OK, "bad v3 migration returns error");
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 2, "user_version stayed 2 after rollback");

    int tbl_exists = -1;
    CHECK(query_pragma_int(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='should_rollback';", &tbl_exists) == 0 && tbl_exists == 0,
          "rolled back table does not exist");

    /* Valid v3 migration succeeds */
    const K93SQLiteMigration good_v3[1] = {
        { 3, "ALTER TABLE logs ADD COLUMN level INTEGER DEFAULT 0;" }
    };
    CHECK(k93_sqlite_migrate(db, good_v3, 1) == SQLITE_OK, "valid v3 migration succeeds");
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 3, "user_version == 3");

    /* Regression: reject non-positive, duplicate, and out-of-order migration versions */
    const K93SQLiteMigration zero_mig[1] = { { 0, "SELECT 1;" } };
    const K93SQLiteMigration neg_mig[1] = { { -5, "SELECT 1;" } };
    const K93SQLiteMigration dup_mig[2] = { { 4, "SELECT 1;" }, { 4, "SELECT 2;" } };
    const K93SQLiteMigration desc_mig[2] = { { 5, "SELECT 1;" }, { 4, "SELECT 2;" } };
    CHECK(k93_sqlite_migrate(db, zero_mig, 1) != SQLITE_OK, "reject migration version 0");
    CHECK(k93_sqlite_migrate(db, neg_mig, 1) != SQLITE_OK, "reject negative migration version");
    CHECK(k93_sqlite_migrate(db, dup_mig, 2) != SQLITE_OK, "reject duplicate migration versions");
    CHECK(k93_sqlite_migrate(db, desc_mig, 2) != SQLITE_OK, "reject descending migration versions");
    CHECK(k93_sqlite_user_version(db, &ver) == SQLITE_OK && ver == 3, "user_version unchanged after invalid migrations");

    k93_sqlite_release_memory(db);
    CHECK(sqlite3_close(db) == SQLITE_OK, "close appliance db");
}

static void test_utf8_fold_and_atomic_write(const char *tmp_dir) {
    char out[128];
    size_t n = k93_utf8_fold_ascii("Hello WORLD 123!", out, sizeof(out));
    CHECK(n == strlen(out) && strcmp(out, "hello world 123!") == 0, "ascii case folding");

    /* UTF-8 Latin-1 diacritics: "Caf\xc3\xa9 R\xc3\xa9sum\xc3\xa9 \xc3\x9cber Na\xc3\xafve" */
    const char *latin = "Caf\xc3\xa9 R\xc3\xa9sum\xc3\xa9 \xc3\x9c" "ber Na\xc3\xafve";
    n = k93_utf8_fold_ascii(latin, out, sizeof(out));
    CHECK(n == strlen(out) && strcmp(out, "cafe resume uber naive") == 0, "utf8 Latin-1 diacritic folding");

    /* Truncation safety */
    char small[5];
    n = k93_utf8_fold_ascii("ABCDEFGH", small, sizeof(small));
    CHECK(n == 4 && strcmp(small, "abcd") == 0, "fold truncates cleanly with NUL");

    /* Crash-safe atomic file writer */
    char fpath[512];
    snprintf(fpath, sizeof(fpath), "%s/config.json", tmp_dir);
    const char *payload1 = "{\"theme\":\"night\",\"budget_mb\":25}\n";
    CHECK(k93_atomic_write_file(fpath, payload1, strlen(payload1)) == 0, "atomic write create");

    FILE *fp = fopen(fpath, "rb");
    CHECK(fp != NULL, "atomic file readable");
    char rbuf[128] = {0};
    if (fp) {
        size_t got = fread(rbuf, 1, sizeof(rbuf) - 1, fp);
        fclose(fp);
        CHECK(got == strlen(payload1) && strcmp(rbuf, payload1) == 0, "atomic file content 1 exact");
    }

    const char *payload2 = "{\"theme\":\"day\"}\n";
    CHECK(k93_atomic_write_file(fpath, payload2, strlen(payload2)) == 0, "atomic write overwrite");
    fp = fopen(fpath, "rb");
    CHECK(fp != NULL, "atomic overwritten file readable");
    memset(rbuf, 0, sizeof(rbuf));
    if (fp) {
        size_t got = fread(rbuf, 1, sizeof(rbuf) - 1, fp);
        fclose(fp);
        CHECK(got == strlen(payload2) && strcmp(rbuf, payload2) == 0, "atomic file content 2 exact");
    }

    /* Verify no stray .tmp files left behind */
    int tmp_found = 0;
    DIR *d = opendir(tmp_dir);
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (strstr(ent->d_name, ".tmp.") != NULL) tmp_found++;
        }
        closedir(d);
    }
    CHECK(tmp_found == 0, "no leftover .tmp files after atomic write");
}

int main(void) {
    char tmp_dir[256];
    snprintf(tmp_dir, sizeof(tmp_dir), "/tmp/k93_test_sqlite_%ld", (long)getpid());
    mkdir(tmp_dir, 0700);

    test_sqlite_pragmas_and_migrations(tmp_dir);
    test_utf8_fold_and_atomic_write(tmp_dir);

    cleanup_dir(tmp_dir);
    printf("test_sqlite: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
