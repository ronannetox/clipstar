/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 *
 * common.c
 *
 */

#include "common.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <unistd.h>

char g_db_path[1024] = {0};
char g_lock_dir[256] = {0};

static const CsMimeExt cs_image_mime_ext_map[] = {
    { "image/png", ".png" },
    { "image/jpeg", ".jpg" },
    { "image/jpg", ".jpg" },
    { "image/webp", ".webp" },
    { "image/tiff", ".tiff" },
    { "image/bmp", ".bmp" },
    { "image/gif", ".gif" },
    { "image/svg+xml", ".svg" },
    { "image/heif", ".heif" },
    { "image/heic", ".heic" },
    { "image/avif", ".avif" },
    { "image/jxl", ".jxl" },
    { "image/vnd.microsoft.icon", ".ico" },
    { "image/x-icon", ".ico" },
    { "image/x-xpixmap", ".xpm" },
    { "image/x-portable-bitmap", ".pbm" },
};

#define CS_IMAGE_MIME_EXT_MAP_N \
    (sizeof(cs_image_mime_ext_map) / sizeof(cs_image_mime_ext_map[0]))

const char *cs_image_ext_for_mime(const char *mime_type) {
    if (!mime_type || !mime_type[0]) return ".img";

    for (size_t i = 0; i < CS_IMAGE_MIME_EXT_MAP_N; i++) {
        if (strcmp(mime_type, cs_image_mime_ext_map[i].mime) == 0) {
            return cs_image_mime_ext_map[i].ext;
        }
    }

    return ".img";
}

int cs_image_mime_is_known(const char *mime_type) {
    if (!mime_type || !mime_type[0]) return 0;

    for (size_t i = 0; i < CS_IMAGE_MIME_EXT_MAP_N; i++) {
        if (strcmp(mime_type, cs_image_mime_ext_map[i].mime) == 0) {
            return 1;
        }
    }

    return 0;
}

int cs_mime_is_multi_url(const char *mime_type) {
    return mime_type && strcmp(mime_type, CS_MIME_MULTI_URL) == 0;
}

static int cs_url_has_ascii_space_or_control(const char *text) {
    if (!text) return 1;

    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p <= 0x20 || *p == 0x7f)
            return 1;
    }

    return 0;
}

static int cs_url_scheme_is_supported(const char *text, size_t scheme_len) {
    return (scheme_len == 4 && strncasecmp(text, "http", 4) == 0) ||
           (scheme_len == 5 && strncasecmp(text, "https", 5) == 0) ||
           (scheme_len == 3 && strncasecmp(text, "ftp", 3) == 0) ||
           (scheme_len == 4 && strncasecmp(text, "ftps", 4) == 0);
}

int cs_is_valid_url_line(const char *text) {
    if (!text || !text[0]) return 0;

    if (cs_url_has_ascii_space_or_control(text))
        return 0;

    const char *scheme_end = strstr(text, "://");
    if (!scheme_end || scheme_end == text)
        return 0;

    size_t scheme_len = (size_t)(scheme_end - text);
    if (!isalpha((unsigned char)text[0]))
        return 0;

    for (size_t i = 1; i < scheme_len; i++) {
        unsigned char c = (unsigned char)text[i];
        if (!isalnum(c) && c != '+' && c != '-' && c != '.')
            return 0;
    }

    if (!cs_url_scheme_is_supported(text, scheme_len))
        return 0;

    const char *authority = scheme_end + 3;
    if (!authority[0] || authority[0] == '/' ||
        authority[0] == '?' || authority[0] == '#')
        return 0;

    if (strstr(authority, "://"))
        return 0;

    size_t host_len = strcspn(authority, "/?#");
    if (host_len == 0)
        return 0;

    for (size_t i = 0; i < host_len; i++) {
        unsigned char c = (unsigned char)authority[i];
        if (c <= 0x20 || c == 0x7f || c == '<' || c == '>' ||
            c == '"' || c == '\'' || c == '\\')
            return 0;
    }

    return 1;
}

static int cs_url_list_append(char **out, size_t *out_len, size_t *out_cap,
                              int count, const char *url, size_t url_len) {
    size_t needed = *out_len + url_len + (count > 0 ? 1U : 0U) + 1U;
    if (needed > *out_cap) {
        size_t new_cap = *out_cap ? *out_cap : 64U;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2U)
                return 0;
            new_cap *= 2U;
        }

        char *tmp = realloc(*out, new_cap);
        if (!tmp)
            return 0;
        *out = tmp;
        *out_cap = new_cap;
    }

    if (count > 0)
        (*out)[(*out_len)++] = '\n';

    memcpy(*out + *out_len, url, url_len);
    *out_len += url_len;
    (*out)[*out_len] = '\0';
    return 1;
}

char *cs_normalize_url_list_alloc(const char *text, int allow_uri_comments) {
    if (!text || !text[0])
        return NULL;

    char *copy = strdup(text);
    if (!copy)
        return NULL;

    char *out = NULL;
    size_t out_len = 0;
    size_t out_cap = 0;
    int count = 0;

    char *line_save = NULL;
    char *line = strtok_r(copy, "\n", &line_save);
    while (line) {
        char *p = line;
        while (*p && isspace((unsigned char)*p))
            p++;

        if (allow_uri_comments && *p == '#') {
            line = strtok_r(NULL, "\n", &line_save);
            continue;
        }

        while (*p) {
            while (*p && isspace((unsigned char)*p))
                p++;
            if (!*p)
                break;

            char *start = p;
            while (*p && !isspace((unsigned char)*p))
                p++;

            char saved = *p;
            *p = '\0';
            if (!cs_is_valid_url_line(start) ||
                !cs_url_list_append(&out, &out_len, &out_cap,
                                    count, start, strlen(start))) {
                free(out);
                free(copy);
                return NULL;
            }
            count++;
            *p = saved;
        }

        line = strtok_r(NULL, "\n", &line_save);
    }

    free(copy);

    if (count == 0) {
        free(out);
        return NULL;
    }

    return out;
}

int cs_count_url_items(const char *normalized_urls) {
    if (!normalized_urls || !normalized_urls[0])
        return 0;

    int count = 1;
    for (const char *p = normalized_urls; *p; p++) {
        if (*p == '\n')
            count++;
    }
    return count;
}

void resolve_db_path(void) {
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");

    if (xdg && xdg[0] != '\0') {
        snprintf(g_db_path, sizeof(g_db_path), "%s/clipstar/clipstar.db", xdg);
        return;
    }
    if (!home || home[0] == '\0') {
        struct passwd *pw = getpwuid(getuid());
        if (pw) home = pw->pw_dir;
    }
    if (home)
        snprintf(g_db_path, sizeof(g_db_path),
                 "%s/.local/share/clipstar/clipstar.db", home);
    else
        snprintf(g_db_path, sizeof(g_db_path), "/tmp/clipstar.db");
}

void resolve_lock_dir(void) {
    uid_t uid = getuid();
    snprintf(g_lock_dir, sizeof(g_lock_dir), "/run/user/%d", (int)uid);
}

int acquire_instance_lock(const char *lock_file) {
    int fd = open(lock_file, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return -1;

    struct flock fl = {
        .l_type   = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start  = 0,
        .l_len    = 0,
    };
    
    if (fcntl(fd, F_SETLK, &fl) < 0) {
        close(fd);
        return -1;
    }

    char pid_str[32];
    snprintf(pid_str, sizeof(pid_str), "%d\n", (int)getpid());
    if (write(fd, pid_str, strlen(pid_str)) < 0) {  }
    
    return fd;
}


int cs_instance_lock_is_held(const char *lock_file) {
    if (!lock_file || !lock_file[0]) return 0;

    int fd = open(lock_file, O_RDWR);
    if (fd < 0) return 0;

    struct flock fl = {
        .l_type   = F_WRLCK,
        .l_whence = SEEK_SET,
        .l_start  = 0,
        .l_len    = 0,
    };

    int held = 0;
    if (fcntl(fd, F_GETLK, &fl) == 0)
        held = (fl.l_type != F_UNLCK);

    close(fd);
    return held;
}

void cs_share_socket_path(char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) return;

    if (!g_lock_dir[0])
        resolve_lock_dir();

    size_t dir_len = strnlen(g_lock_dir, sizeof(g_lock_dir));
    size_t name_len = strlen(CS_SHARE_SOCKET_NAME);
    if (dir_len == 0 || dir_len + 1 + name_len + 1 > buf_size) {
        buf[0] = '\0';
        return;
    }

    memcpy(buf, g_lock_dir, dir_len);
    buf[dir_len] = '/';
    memcpy(buf + dir_len + 1, CS_SHARE_SOCKET_NAME, name_len + 1);
}


void cs_db_ensure_app_state(sqlite3 *db) {
    if (!db) return;

    sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS app_state ("
        "  key TEXT PRIMARY KEY,"
        "  value TEXT"
        ");",
        NULL, NULL, NULL);

    sqlite3_exec(db,
        "INSERT OR IGNORE INTO app_state(key, value) "
        "VALUES('active_clip_id', '-1');",
        NULL, NULL, NULL);
}

static int cs_db_has_clip_column(sqlite3 *db, const char *column_name) {
    if (!db || !column_name) return 0;

    sqlite3_stmt *stmt = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(clips);",
                          -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *name = (const char *)sqlite3_column_text(stmt, 1);
            if (name && strcmp(name, column_name) == 0) {
                found = 1;
                break;
            }
        }
        sqlite3_finalize(stmt);
    }
    return found;
}

void cs_db_ensure_link_metadata(sqlite3 *db) {
    if (!db) return;

    sqlite3_busy_timeout(db, 3000);

    char *err = NULL;
    if (!cs_db_has_clip_column(db, "generated") &&
        sqlite3_exec(db,
            "ALTER TABLE clips ADD COLUMN generated INTEGER NOT NULL DEFAULT 0;",
            NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
    }

    err = NULL;
    if (!cs_db_has_clip_column(db, "expires_at") &&
        sqlite3_exec(db,
            "ALTER TABLE clips ADD COLUMN expires_at INTEGER NOT NULL DEFAULT 0;",
            NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
    }

    sqlite3_exec(db,
        "CREATE INDEX IF NOT EXISTS idx_clips_expires_at "
        "ON clips(expires_at);",
        NULL, NULL, NULL);
}

void cs_db_ensure_activation_metadata(sqlite3 *db) {
    if (!db) return;

    sqlite3_busy_timeout(db, 3000);
    cs_db_ensure_app_state(db);

    char *err = NULL;
    if (!cs_db_has_clip_column(db, "activation_seq") &&
        sqlite3_exec(db,
            "ALTER TABLE clips ADD COLUMN activation_seq INTEGER NOT NULL DEFAULT 0;",
            NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
    }

    sqlite3_exec(db,
        "CREATE INDEX IF NOT EXISTS idx_clips_activation_seq "
        "ON clips(activation_seq DESC);",
        NULL, NULL, NULL);

    long long max_seq = 0;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT COALESCE(MAX(activation_seq), 0) FROM clips;",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            max_seq = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }

    long long stored_seq = 0;
    stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT value FROM app_state WHERE key = 'activation_seq_counter';",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *value = (const char *)sqlite3_column_text(stmt, 0);
            if (value && value[0]) stored_seq = atoll(value);
        }
        sqlite3_finalize(stmt);
    }

    if (stored_seq < max_seq) stored_seq = max_seq;

    char value[32];
    snprintf(value, sizeof(value), "%lld", stored_seq);
    stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO app_state(key, value) VALUES('activation_seq_counter', ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, value, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
}

int cs_db_delete_expired_clips(sqlite3 *db, int64_t now) {
    if (!db || now <= 0) return 0;

    long long active_id = cs_db_get_active_clip_id(db);
    sqlite3_stmt *stmt = NULL;

    if (sqlite3_prepare_v2(db,
        "DELETE FROM clips WHERE expires_at > 0 AND expires_at <= ?;",
        -1, &stmt, NULL) != SQLITE_OK) {
        return 0;
    }

    sqlite3_bind_int64(stmt, 1, now);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);

    int deleted = sqlite3_changes(db);
    if (deleted > 0 && active_id >= 0) {
        stmt = NULL;
        int still_exists = 0;
        if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM clips WHERE id = ? LIMIT 1;",
            -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, active_id);
            still_exists = (sqlite3_step(stmt) == SQLITE_ROW);
            sqlite3_finalize(stmt);
        }

        if (!still_exists)
            cs_db_set_active_clip_id(db, -1);
    }

    return deleted;
}

void cs_db_set_active_clip_id(sqlite3 *db, long long id) {
    if (!db) return;

    cs_db_ensure_app_state(db);

    int transaction_started = 0;
    if (sqlite3_get_autocommit(db) != 0) {
        if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK)
            return;
        transaction_started = 1;
    }

    if (id >= 0) {
        long long counter = 0;
        long long max_seq = 0;
        sqlite3_stmt *stmt = NULL;

        if (sqlite3_prepare_v2(db,
            "SELECT value FROM app_state WHERE key = 'activation_seq_counter';",
            -1, &stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                const char *value = (const char *)sqlite3_column_text(stmt, 0);
                if (value && value[0]) counter = atoll(value);
            }
            sqlite3_finalize(stmt);
        }

        stmt = NULL;
        if (sqlite3_prepare_v2(db,
            "SELECT COALESCE(MAX(activation_seq), 0) FROM clips;",
            -1, &stmt, NULL) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW)
                max_seq = sqlite3_column_int64(stmt, 0);
            sqlite3_finalize(stmt);
        }

        if (counter < max_seq) counter = max_seq;
        if (counter < LLONG_MAX) counter++;

        stmt = NULL;
        int update_ok = 0;
        if (sqlite3_prepare_v2(db,
            "UPDATE clips SET activation_seq = ? WHERE id = ?;",
            -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, counter);
            sqlite3_bind_int64(stmt, 2, id);
            update_ok = sqlite3_step(stmt) == SQLITE_DONE;
            if (update_ok && sqlite3_changes(db) <= 0)
                id = -1;
            sqlite3_finalize(stmt);
        }

        if (!update_ok) {
            if (transaction_started)
                sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
            return;
        }

        if (id >= 0) {
            char counter_text[32];
            snprintf(counter_text, sizeof(counter_text), "%lld", counter);
            stmt = NULL;
            int counter_ok = 0;
            if (sqlite3_prepare_v2(db,
                "INSERT INTO app_state(key, value) "
                "VALUES('activation_seq_counter', ?) "
                "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
                -1, &stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_text(stmt, 1, counter_text, -1, SQLITE_TRANSIENT);
                counter_ok = sqlite3_step(stmt) == SQLITE_DONE;
                sqlite3_finalize(stmt);
            }

            if (!counter_ok) {
                if (transaction_started)
                    sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
                return;
            }
        }
    }

    sqlite3_stmt *stmt = NULL;
    int active_ok = 0;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO app_state(key, value) VALUES('active_clip_id', ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
        -1, &stmt, NULL) == SQLITE_OK) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", id);
        sqlite3_bind_text(stmt, 1, buf, -1, SQLITE_TRANSIENT);
        active_ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }

    if (transaction_started) {
        sqlite3_exec(db, active_ok ? "COMMIT;" : "ROLLBACK;",
                     NULL, NULL, NULL);
    }
}

long long cs_db_get_active_clip_id(sqlite3 *db) {
    if (!db) return -1;

    cs_db_ensure_app_state(db);

    sqlite3_stmt *stmt = NULL;
    long long id = -1;
    if (sqlite3_prepare_v2(db,
        "SELECT value FROM app_state WHERE key = 'active_clip_id';",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *value = (const char *)sqlite3_column_text(stmt, 0);
            if (value && value[0]) id = atoll(value);
        }
        sqlite3_finalize(stmt);
    }

    return id;
}
