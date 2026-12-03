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
 * clipstar-daemon.c
 *
 * Daemon that watches the X11 CLIPBOARD selection (via Xlib / XWayland)
 * and persists every change into the clipstar SQLite database.
 *
 * Build:
 *   cc -O2 -o clipstar-daemon clipstar-daemon.c $(pkg-config --libs --cflags x11 sqlite3 libcurl libqrencode) -lpthread
 *
 * Run:
 *   ./clipstar --daemon &
 *   # or via systemd user unit (see clipstar.service)
 */

#include "clipstar-daemon.h"
#include "common.h"

#include <X11/Xlib.h>
#include <X11/Xatom.h>
#include <sqlite3.h>
#include <curl/curl.h>
#include <qrencode.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <poll.h>
#include <stdatomic.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define CS_MAX_TEXT_LEN (8 * 1024 * 1024)
#define CS_MAX_IMG_LEN  (32 * 1024 * 1024)
#define CS_POLL_MS      250
#define CS_MULTI_URL_GUARD_SEC 10
#define CS_EDITED_TEXT_GUARD_SEC 15
#define CS_GENERATED_LINK_GUARD_SEC 30
#define CS_EXPIRY_CLEANUP_INTERVAL_SEC 5

static Atom CS_ATOM_CLIPBOARD;
static Atom CS_ATOM_TARGETS;
static Atom CS_ATOM_INCR;
static Atom CS_ATOM_UTF8_STRING;

static Atom CS_ATOM_TEXT;
static Atom CS_ATOM_TEXT_PLAIN;
static Atom CS_ATOM_TEXT_PLAIN_UTF8;
static Atom CS_ATOM_URI_LIST;
static Atom CS_ATOM_GNOME_FILES;
static Atom CS_ATOM_PNG;
static Atom CS_ATOM_JPEG;
static Atom CS_ATOM_BMP;
static Atom CS_ATOM_TIFF;
static Atom CS_ATOM_WEBP;
static Atom CS_ATOM_GIF;
static Atom CS_ATOM_SVG;
static Atom CS_ATOM_HEIF;
static Atom CS_ATOM_AVIF;
static Atom CS_ATOM_HEIC;
static Atom CS_ATOM_JXL;
static Atom CS_ATOM_ICO;
static Atom CS_ATOM_XPM;
static Atom CS_ATOM_PBM;
static Atom CS_ATOM_PROPERTY;

static volatile sig_atomic_t g_running = 1;
static sqlite3              *g_db      = NULL;
static Display              *g_dpy     = NULL;
static Window                g_win     = None;

#define CS_OPENED_PATH_TEXT_GUARD_SEC 300
#define CS_FILE_FALLBACK_HANDOFF_SEC  15

static int64_t g_last_file_clip_id    = -1;
static int64_t g_last_file_cleared_at = 0;

static void cs_sig_handler(int sig) {
    (void)sig;
    g_running = 0;
}

#define LOG(fmt, ...) \
    do { \
        time_t _t = time(NULL); \
        struct tm _tm; \
        localtime_r(&_t, &_tm); \
        fprintf(stderr, "[%02d:%02d:%02d] clipstar-daemon: " fmt "\n", \
                _tm.tm_hour, _tm.tm_min, _tm.tm_sec, ##__VA_ARGS__); \
    } while(0)

static char *cs_trim_ascii_in_place(char *s);
static void cs_percent_decode(const char *src, char *out, size_t out_size);
static int cs_file_payload_is_cut(const unsigned char *data, size_t len);
static char *cs_make_preview(int type, const char *text,
                             const void *blob, size_t blob_len,
                             const char *mime_type);

#define CS_SHARE_PASTE_URL "https://dpaste.com/api/v2/"
#define CS_SHARE_PASTE_FALLBACK_URL "https://dpaste.org/api/"
#define CS_SHARE_SHORTEN_PRIMARY_URL "https://is.gd/create.php?format=simple&url="
#define CS_SHARE_SHORTEN_FALLBACK1_URL "https://v.gd/create.php?format=simple&url="
#define CS_SHARE_SHORTEN_FALLBACK2_URL "https://da.gd/s?url="
#define CS_SHARE_EXPIRY_DAYS "7"
#define CS_SHARE_EXPIRY_SECONDS (7LL * 24LL * 60LL * 60LL)
#define CS_SHARE_EXPIRY_SECONDS_STR "604800"
#define CS_SHARE_CONNECT_TIMEOUT_MS 3500L
#define CS_SHARE_TIMEOUT_MS 10000L
#define CS_SHARE_RESPONSE_MAX (64U * 1024U)

typedef struct {
    char   *data;
    size_t  len;
    size_t  cap;
    char    location[4096];
    char    expires[256];
} CsShareHttpResponse;

typedef struct {
    uint32_t operation;
    uint32_t item_count;
    uint32_t payload_size;
    int64_t  clip_ids[CS_SHARE_MAX_ITEMS];
    char     inline_payload[CS_SHARE_INLINE_MAX + 1U];
} CsShareJob;

typedef enum {
    CS_SHARE_INPUT_PASTE,
    CS_SHARE_INPUT_URLS
} CsShareInputKind;

typedef struct {
    CsShareInputKind kind;
    char            *paste_text;
    char           **urls;
    size_t           url_count;
} CsShareInput;

static pthread_mutex_t g_share_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_share_cond  = PTHREAD_COND_INITIALIZER;
static pthread_t       g_share_worker_thread;
static pthread_t       g_share_server_thread;
static int             g_share_worker_started = 0;
static int             g_share_server_started = 0;
static int             g_share_listen_fd = -1;
static atomic_int      g_share_stopping = 0;
static int             g_share_busy = 0;
static int             g_share_has_job = 0;
static CsShareJob      g_share_job;
static sqlite3        *g_share_db = NULL;
static CURL           *g_share_curl = NULL;
static char            g_share_socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static int64_t         g_next_expiry_cleanup = 0;

static int cs_share_write_full(int fd, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 1;
}

static int cs_share_read_full(int fd, void *buf, size_t len) {
    unsigned char *p = (unsigned char *)buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 1;
}

static void cs_share_reply_set(CsShareReply *reply, CsShareReplyCode code,
                               const char *message) {
    if (!reply) return;
    memset(reply, 0, sizeof(*reply));
    reply->code = (int32_t)code;
    snprintf(reply->message, sizeof(reply->message), "%s", message ? message : "");
}

static int cs_share_app_state_set(sqlite3 *db, const char *key,
                                  const char *value) {
    if (!db || !key) return 0;

    sqlite3_stmt *stmt = NULL;
    int ok = 0;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO app_state(key, value) VALUES(?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, value ? value : "", -1, SQLITE_TRANSIENT);
        ok = (sqlite3_step(stmt) == SQLITE_DONE);
        sqlite3_finalize(stmt);
    }
    return ok;
}

static int64_t cs_share_app_state_get_int64(sqlite3 *db, const char *key,
                                            int64_t fallback) {
    if (!db || !key) return fallback;

    sqlite3_stmt *stmt = NULL;
    int64_t value = fallback;
    if (sqlite3_prepare_v2(db,
        "SELECT value FROM app_state WHERE key = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *text = (const char *)sqlite3_column_text(stmt, 0);
            if (text && text[0]) value = (int64_t)strtoll(text, NULL, 10);
        }
        sqlite3_finalize(stmt);
    }
    return value;
}

static int cs_share_prepare_generated_guard(sqlite3 *db,
                                            const char *text,
                                            int64_t expires_at,
                                            int is_multi_url) {
    if (!db || !text || !text[0]) return 0;

    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK)
        return 0;

    char now_text[32];
    char expires_text[32];
    snprintf(now_text, sizeof(now_text), "%" PRId64, (int64_t)time(NULL));
    snprintf(expires_text, sizeof(expires_text), "%" PRId64, expires_at);

    int ok = cs_share_app_state_set(db, "generated_link_guard_time", now_text) &&
             cs_share_app_state_set(db, "generated_link_guard_expires_at",
                                    expires_text) &&
             cs_share_app_state_set(db, "generated_link_guard_text", text);

    if (ok && is_multi_url) {
        ok = cs_share_app_state_set(db, "multi_url_guard_text", text) &&
             cs_share_app_state_set(db, "multi_url_guard_time", now_text);
    }

    if (ok) {
        if (sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK)
            ok = 0;
    }
    if (!ok)
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);

    return ok;
}

static void cs_share_clear_generated_guard(sqlite3 *db,
                                           const char *text,
                                           int clear_multi_url) {
    if (!db) return;

    sqlite3_exec(db,
        "DELETE FROM app_state WHERE key IN "
        "('generated_link_guard_text', 'generated_link_guard_time', "
        " 'generated_link_guard_expires_at');",
        NULL, NULL, NULL);

    if (clear_multi_url && text) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db,
            "DELETE FROM app_state "
            "WHERE key IN ('multi_url_guard_text', 'multi_url_guard_time') "
            "AND EXISTS (SELECT 1 FROM app_state "
            "            WHERE key='multi_url_guard_text' AND value=?);",
            -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
        }
    }
}

static int64_t cs_share_publish_result(sqlite3 *db, int success,
                                       const char *message,
                                       const char *result_url,
                                       int64_t result_clip_id) {
    if (!db) return -1;

    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK)
        return -1;

    int64_t event_id = cs_share_app_state_get_int64(db, "share_event_id", 0) + 1;
    char event_text[32];
    char clip_id_text[32];
    snprintf(event_text, sizeof(event_text), "%" PRId64, event_id);
    snprintf(clip_id_text, sizeof(clip_id_text), "%" PRId64, result_clip_id);

    int ok = cs_share_app_state_set(db, "share_message", message ? message : "") &&
             cs_share_app_state_set(db, "share_result_url", result_url ? result_url : "") &&
             cs_share_app_state_set(db, "share_result_clip_id", clip_id_text) &&
             cs_share_app_state_set(db, "share_success", success ? "1" : "0") &&
             cs_share_app_state_set(db, "share_event_id", event_text);

    if (ok) {
        if (sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK)
            ok = 0;
    }
    if (!ok)
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);

    return ok ? event_id : -1;
}

static int cs_share_notify(int success, const char *message) {
    const char *title = success ? "clipstar — Task complete"
                                : "clipstar — Task failed";
    char *const argv[] = {
        (char *)"notify-send",
        (char *)"--app-name=clipstar",
        (char *)"--icon=clipstar",
        (char *)title,
        (char *)(message ? message : ""),
        NULL,
    };

    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "notify-send", NULL, NULL, argv, environ);
    if (rc != 0) return 0;

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void cs_share_mark_notified(sqlite3 *db, int64_t event_id) {
    char text[32];
    snprintf(text, sizeof(text), "%" PRId64, event_id);
    cs_share_app_state_set(db, "share_event_notified", text);
}

static void cs_share_deliver_result(sqlite3 *db, int64_t event_id,
                                    int success, const char *message) {
    char tui_lock[320];
    snprintf(tui_lock, sizeof(tui_lock), "%s/clipstar.lock", g_lock_dir);

    if (!cs_instance_lock_is_held(tui_lock)) {
        if (cs_share_notify(success, message))
            cs_share_mark_notified(db, event_id);
        return;
    }

    for (int i = 0; i < 15; i++) {
        int64_t ack = cs_share_app_state_get_int64(db, "share_event_ack", 0);
        if (ack >= event_id) return;

        if (!cs_instance_lock_is_held(tui_lock)) {
            if (cs_share_notify(success, message))
                cs_share_mark_notified(db, event_id);
            return;
        }

        struct timespec ts = { .tv_sec = 0, .tv_nsec = 20 * 1000000L };
        nanosleep(&ts, NULL);
    }
}

static int cs_share_run_clipboard_command(char *const argv[],
                                          const void *data,
                                          size_t data_len) {
    if (!data || data_len == 0) return 0;

    int pfd[2];
    if (pipe(pfd) < 0) return 0;

    int devnull = open("/dev/null", O_WRONLY);

    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc != 0) {
        if (devnull >= 0) close(devnull);
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }

    int actions_ok =
        posix_spawn_file_actions_adddup2(&actions, pfd[0], STDIN_FILENO) == 0 &&
        posix_spawn_file_actions_addclose(&actions, pfd[0]) == 0 &&
        posix_spawn_file_actions_addclose(&actions, pfd[1]) == 0;
    if (actions_ok && devnull >= 0) {
        actions_ok =
            posix_spawn_file_actions_adddup2(&actions, devnull, STDOUT_FILENO) == 0 &&
            posix_spawn_file_actions_adddup2(&actions, devnull, STDERR_FILENO) == 0 &&
            posix_spawn_file_actions_addclose(&actions, devnull) == 0;
    }

    if (!actions_ok) {
        posix_spawn_file_actions_destroy(&actions);
        if (devnull >= 0) close(devnull);
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }

    pid_t pid = -1;
    rc = posix_spawnp(&pid, argv[0], &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    if (devnull >= 0) close(devnull);
    close(pfd[0]);

    if (rc != 0) {
        close(pfd[1]);
        return 0;
    }

    int wrote = cs_share_write_full(pfd[1], data, data_len);
    close(pfd[1]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
    return wrote && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int cs_share_clipboard_pipe_data(const void *data, size_t data_len,
                                        const char *mime_type) {
    if (!data || data_len == 0 || !mime_type || !mime_type[0]) return 0;

    const char *wayland = getenv("WAYLAND_DISPLAY");
    if (wayland && wayland[0]) {
        char *const wl_argv[] = {
            (char *)"wl-copy",
            (char *)"--type",
            (char *)mime_type,
            NULL,
        };
        if (cs_share_run_clipboard_command(wl_argv, data, data_len))
            return 1;
    }

    const char *xclip_target =
        (strcmp(mime_type, "text/plain;charset=utf-8") == 0)
            ? "UTF8_STRING"
            : mime_type;
    char *const xclip_argv[] = {
        (char *)"xclip",
        (char *)"-selection",
        (char *)"clipboard",
        (char *)"-target",
        (char *)xclip_target,
        NULL,
    };
    return cs_share_run_clipboard_command(xclip_argv, data, data_len);
}

static int cs_share_clipboard_pipe(const char *text) {
    if (!text || !text[0]) return 0;
    return cs_share_clipboard_pipe_data(text, strlen(text),
                                        "text/plain;charset=utf-8");
}

static int64_t cs_share_store_generated_text_clip(sqlite3 *db,
                                                  const char *text,
                                                  int64_t expires_at,
                                                  int is_multi_url) {
    if (!db || !text || !text[0]) return -1;

    int type = is_multi_url ? CS_TYPE_MULTI : CS_TYPE_URL;
    const char *mime_type = is_multi_url
        ? CS_MIME_MULTI_URL
        : "text/plain;charset=utf-8";
    int64_t now = (int64_t)time(NULL);
    int64_t clip_id = -1;

    if (sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK)
        return -1;

    sqlite3_stmt *stmt = NULL;
    int updated = 0;
    const char *sql_upd =
        "UPDATE clips SET timestamp = ?, generated = 1, "
        "expires_at = CASE WHEN ? > 0 THEN ? ELSE expires_at END "
        "WHERE type = ? AND text = ?;";
    if (sqlite3_prepare_v2(db, sql_upd, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, now);
        sqlite3_bind_int64(stmt, 2, expires_at);
        sqlite3_bind_int64(stmt, 3, expires_at);
        sqlite3_bind_int(stmt, 4, type);
        sqlite3_bind_text(stmt, 5, text, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) > 0)
            updated = 1;
        sqlite3_finalize(stmt);
    }

    if (updated) {
        stmt = NULL;
        if (sqlite3_prepare_v2(db,
            "SELECT id FROM clips WHERE type = ? AND text = ? "
            "ORDER BY timestamp DESC, id DESC LIMIT 1;",
            -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, type);
            sqlite3_bind_text(stmt, 2, text, -1, SQLITE_STATIC);
            if (sqlite3_step(stmt) == SQLITE_ROW)
                clip_id = sqlite3_column_int64(stmt, 0);
            sqlite3_finalize(stmt);
        }
    } else {
        char *preview = cs_make_preview(type, text, NULL, 0, mime_type);
        stmt = NULL;
        const char *sql_ins =
            "INSERT INTO clips(type,text,blob,mime_type,preview,timestamp,"
            "starred,generated,expires_at) VALUES(?,?,NULL,?,?,?,0,1,?);";
        if (sqlite3_prepare_v2(db, sql_ins, -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, type);
            sqlite3_bind_text(stmt, 2, text, -1, SQLITE_STATIC);
            sqlite3_bind_text(stmt, 3, mime_type, -1, SQLITE_STATIC);
            sqlite3_bind_text(stmt, 4, preview ? preview : text,
                              -1, SQLITE_STATIC);
            sqlite3_bind_int64(stmt, 5, now);
            sqlite3_bind_int64(stmt, 6, expires_at);
            if (sqlite3_step(stmt) == SQLITE_DONE)
                clip_id = sqlite3_last_insert_rowid(db);
            sqlite3_finalize(stmt);
        }
        free(preview);
    }

    if (clip_id > 0)
        cs_db_set_active_clip_id(db, clip_id);

    if (clip_id > 0) {
        if (sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
            sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
            return -1;
        }
    } else {
        sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    }

    return clip_id;
}

static int64_t cs_share_find_image_clip_id(sqlite3 *db,
                                           const void *blob,
                                           size_t blob_len) {
    if (!db || !blob || blob_len == 0 || blob_len > INT_MAX) return -1;

    sqlite3_stmt *stmt = NULL;
    int64_t clip_id = -1;
    if (sqlite3_prepare_v2(db,
        "SELECT id FROM clips "
        "WHERE type = ? AND length(blob) = ? AND blob = ? "
        "ORDER BY timestamp DESC, id DESC LIMIT 1;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, CS_TYPE_IMAGE);
        sqlite3_bind_int(stmt, 2, (int)blob_len);
        sqlite3_bind_blob(stmt, 3, blob, (int)blob_len, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW)
            clip_id = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }
    return clip_id;
}

static int64_t cs_share_wait_for_image_clip(sqlite3 *db,
                                            const void *blob,
                                            size_t blob_len,
                                            int timeout_ms) {
    int64_t candidate = -1;
    int64_t deadline = 0;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    deadline = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + timeout_ms;

    for (;;) {
        candidate = cs_share_find_image_clip_id(db, blob, blob_len);
        if (candidate > 0 && cs_db_get_active_clip_id(db) == candidate)
            return candidate;

        clock_gettime(CLOCK_MONOTONIC, &now);
        int64_t current = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
        if (current >= deadline)
            break;

        struct timespec delay = { .tv_sec = 0, .tv_nsec = 25 * 1000000L };
        nanosleep(&delay, NULL);
    }

    return candidate;
}

static size_t cs_share_write_callback(char *ptr, size_t size, size_t nmemb,
                                      void *userdata) {
    CsShareHttpResponse *response = (CsShareHttpResponse *)userdata;
    size_t bytes = size * nmemb;
    if (!response || bytes == 0) return bytes;

    if (response->len + bytes + 1 > CS_SHARE_RESPONSE_MAX)
        return 0;

    size_t need = response->len + bytes + 1;
    if (need > response->cap) {
        size_t new_cap = response->cap ? response->cap : 1024;
        while (new_cap < need) new_cap *= 2;
        if (new_cap > CS_SHARE_RESPONSE_MAX) new_cap = CS_SHARE_RESPONSE_MAX;

        char *tmp = realloc(response->data, new_cap);
        if (!tmp) return 0;
        response->data = tmp;
        response->cap = new_cap;
    }

    memcpy(response->data + response->len, ptr, bytes);
    response->len += bytes;
    response->data[response->len] = '\0';
    return bytes;
}

static size_t cs_share_header_callback(char *ptr, size_t size, size_t nmemb,
                                       void *userdata) {
    CsShareHttpResponse *response = (CsShareHttpResponse *)userdata;
    size_t bytes = size * nmemb;
    if (!response || bytes == 0) return bytes;

    char *target = NULL;
    size_t target_size = 0;
    size_t prefix_len = 0;

    if (bytes > strlen("Location:") &&
        strncasecmp(ptr, "Location:", strlen("Location:")) == 0) {
        target = response->location;
        target_size = sizeof(response->location);
        prefix_len = strlen("Location:");
    } else if (bytes > strlen("Expires:") &&
               strncasecmp(ptr, "Expires:", strlen("Expires:")) == 0) {
        target = response->expires;
        target_size = sizeof(response->expires);
        prefix_len = strlen("Expires:");
    }

    if (target) {
        const char *start = ptr + prefix_len;
        const char *end = ptr + bytes;
        while (start < end && isspace((unsigned char)*start)) start++;
        while (end > start && isspace((unsigned char)*(end - 1))) end--;

        size_t len = (size_t)(end - start);
        if (len >= target_size)
            len = target_size - 1;
        memcpy(target, start, len);
        target[len] = '\0';
    }

    return bytes;
}

static int cs_share_progress_callback(void *clientp, curl_off_t dltotal,
                                      curl_off_t dlnow, curl_off_t ultotal,
                                      curl_off_t ulnow) {
    (void)clientp;
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    return (!g_running || atomic_load(&g_share_stopping)) ? 1 : 0;
}

static void cs_share_response_reset(CsShareHttpResponse *response) {
    if (!response) return;
    free(response->data);
    memset(response, 0, sizeof(*response));
}

static char *cs_share_trim_url_alloc(const char *text) {
    if (!text) return NULL;

    while (*text && isspace((unsigned char)*text)) text++;
    const char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)*(end - 1))) end--;

    size_t len = (size_t)(end - text);
    if (len == 0 || len > 4095) return NULL;

    char *url = strndup(text, len);
    if (!url) return NULL;

    if (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) {
        free(url);
        return NULL;
    }
    return url;
}

static void cs_share_configure_curl(CURL *curl, CsShareHttpResponse *response,
                                    char error[CURL_ERROR_SIZE]) {
    curl_easy_reset(curl);
    memset(error, 0, CURL_ERROR_SIZE);

    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     "clipstar/" CLIPSTAR_VERSION " desktop clipboard manager");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     CS_SHARE_CONNECT_TIMEOUT_MS);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, CS_SHARE_TIMEOUT_MS);
    curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 3L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
#if LIBCURL_VERSION_NUM >= 0x073B00
    curl_easy_setopt(curl, CURLOPT_HAPPY_EYEBALLS_TIMEOUT_MS, 100L);
#endif
#if LIBCURL_VERSION_NUM >= 0x074100
    curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, 30L);
#endif
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, cs_share_write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, response);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, cs_share_header_callback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, response);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, cs_share_progress_callback);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
}

static char *cs_share_create_paste_via(CURL *curl, const char *endpoint,
                                       const char *expiry_field,
                                       const char *expiry_value,
                                       const char *extra_field,
                                       const char *extra_value,
                                       const char *text,
                                       int64_t *expires_at_out,
                                       CURLcode *curl_result_out,
                                       long *http_code_out,
                                       char *error_message,
                                       size_t error_message_size) {
    if (curl_result_out) *curl_result_out = CURLE_OK;
    if (http_code_out) *http_code_out = 0;

    CsShareHttpResponse response = {0};
    char curl_error[CURL_ERROR_SIZE];
    cs_share_configure_curl(curl, &response, curl_error);
    curl_easy_setopt(curl, CURLOPT_URL, endpoint);

    struct curl_slist *headers = curl_slist_append(NULL, "Expect:");
    if (headers)
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    size_t text_len = strlen(text);
    char *form_body = NULL;
    curl_mime *mime = NULL;

    if (text_len <= 256U * 1024U) {
        char *escaped = curl_easy_escape(curl, text, (int)text_len);
        if (!escaped) {
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot create paste: insufficient memory.");
            return NULL;
        }

        size_t body_cap = strlen("content=") + strlen(escaped) +
                          1 + strlen(expiry_field) + 1 + strlen(expiry_value) +
                          (extra_field && extra_value
                               ? 1 + strlen(extra_field) + 1 + strlen(extra_value)
                               : 0) +
                          1;
        form_body = malloc(body_cap);
        if (!form_body) {
            curl_free(escaped);
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot create paste request: insufficient memory.");
            return NULL;
        }

        int written;
        if (extra_field && extra_value) {
            written = snprintf(form_body, body_cap,
                               "content=%s&%s=%s&%s=%s",
                               escaped, expiry_field, expiry_value,
                               extra_field, extra_value);
        } else {
            written = snprintf(form_body, body_cap,
                               "content=%s&%s=%s",
                               escaped, expiry_field, expiry_value);
        }
        curl_free(escaped);

        if (written < 0 || (size_t)written >= body_cap) {
            free(form_body);
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot prepare paste request.");
            return NULL;
        }

        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, form_body);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                         (curl_off_t)written);
    } else {
        mime = curl_mime_init(curl);
        if (!mime) {
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot create paste: insufficient memory.");
            return NULL;
        }

        curl_mimepart *part = curl_mime_addpart(mime);
        if (!part ||
            curl_mime_name(part, "content") != CURLE_OK ||
            curl_mime_data(part, text, text_len) != CURLE_OK) {
            curl_mime_free(mime);
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot create paste request: insufficient memory.");
            return NULL;
        }

        part = curl_mime_addpart(mime);
        if (!part ||
            curl_mime_name(part, expiry_field) != CURLE_OK ||
            curl_mime_data(part, expiry_value,
                           CURL_ZERO_TERMINATED) != CURLE_OK) {
            curl_mime_free(mime);
            if (headers) curl_slist_free_all(headers);
            snprintf(error_message, error_message_size,
                     "Cannot create paste request: insufficient memory.");
            return NULL;
        }

        if (extra_field && extra_value) {
            part = curl_mime_addpart(mime);
            if (!part ||
                curl_mime_name(part, extra_field) != CURLE_OK ||
                curl_mime_data(part, extra_value,
                               CURL_ZERO_TERMINATED) != CURLE_OK) {
                curl_mime_free(mime);
                if (headers) curl_slist_free_all(headers);
                snprintf(error_message, error_message_size,
                         "Cannot create paste request: insufficient memory.");
                return NULL;
            }
        }

        curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    }

    CURLcode result = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

    if (curl_result_out) *curl_result_out = result;
    if (http_code_out) *http_code_out = http_code;

    char *url = NULL;
    if (result == CURLE_OK && (http_code == 201 || http_code == 200)) {
        if (response.location[0])
            url = cs_share_trim_url_alloc(response.location);
        if (!url && response.data)
            url = cs_share_trim_url_alloc(response.data);

        if (url && expires_at_out) {
            time_t parsed = response.expires[0]
                ? curl_getdate(response.expires, NULL) : (time_t)-1;
            *expires_at_out = parsed > 0
                ? (int64_t)parsed
                : (int64_t)time(NULL) + CS_SHARE_EXPIRY_SECONDS;
        }
    }

    if (!url) {
        if (result != CURLE_OK) {
            snprintf(error_message, error_message_size,
                     "Paste upload failed: %.150s",
                     curl_error[0] ? curl_error : curl_easy_strerror(result));
        } else if (http_code == 413) {
            snprintf(error_message, error_message_size,
                     "Paste upload failed: content is too large for the paste service.");
        } else {
            snprintf(error_message, error_message_size,
                     "Paste service returned HTTP %ld.", http_code);
        }
    }

    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, NULL);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, NULL);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, NULL);
    if (headers) curl_slist_free_all(headers);
    if (mime) curl_mime_free(mime);
    free(form_body);
    cs_share_response_reset(&response);
    return url;
}

static char *cs_share_create_paste(CURL *curl, const char *text,
                                   int64_t *expires_at_out,
                                   char *error_message,
                                   size_t error_message_size) {
    CURLcode curl_result = CURLE_OK;
    long http_code = 0;

    char *url = cs_share_create_paste_via(
        curl, CS_SHARE_PASTE_URL,
        "expiry_days", CS_SHARE_EXPIRY_DAYS,
        NULL, NULL,
        text, expires_at_out,
        &curl_result, &http_code,
        error_message, error_message_size);
    if (url) return url;

    int retryable = (curl_result != CURLE_OK) ||
                    http_code == 404 || http_code == 429 || http_code >= 500;
    if (!retryable || !g_running || atomic_load(&g_share_stopping))
        return NULL;

    char fallback_error[CS_SHARE_MESSAGE_LEN] = {0};
    url = cs_share_create_paste_via(
        curl, CS_SHARE_PASTE_FALLBACK_URL,
        "expires", CS_SHARE_EXPIRY_SECONDS_STR,
        "format", "url",
        text, expires_at_out,
        &curl_result, &http_code,
        fallback_error, sizeof(fallback_error));
    if (!url && !error_message[0] && fallback_error[0])
        snprintf(error_message, error_message_size, "%s", fallback_error);
    return url;
}

static int cs_share_contains_case_insensitive(const char *text,
                                              const char *needle) {
    if (!text || !needle || !needle[0]) return 0;

    size_t needle_len = strlen(needle);
    for (const char *p = text; *p; p++) {
        if (strncasecmp(p, needle, needle_len) == 0)
            return 1;
    }

    return 0;
}

static int cs_share_url_is_our_short_link(const char *url) {
    if (!url) return 0;

    const char *host = strstr(url, "://");
    if (!host) return 0;
    host += 3;

    const char *authority_end = host + strcspn(host, "/?#");
    const char *at = NULL;
    for (const char *p = host; p < authority_end; p++) {
        if (*p == '@') at = p;
    }
    if (at) host = at + 1;

    if (authority_end <= host) return 0;

    const char *port = host;
    while (port < authority_end && *port != ':') port++;
    size_t host_len = (size_t)(port - host);

    if (host_len > 4 && strncasecmp(host, "www.", 4) == 0) {
        host += 4;
        host_len -= 4;
    }

    return (host_len == 5 && strncasecmp(host, "is.gd", 5) == 0) ||
           (host_len == 4 && strncasecmp(host, "v.gd", 4) == 0) ||
           (host_len == 5 && strncasecmp(host, "da.gd", 5) == 0) ||
           (host_len == 11 && strncasecmp(host, "tinyurl.com", 11) == 0);
}

static int cs_share_is_http_url(const char *url) {
    return url &&
           (strncasecmp(url, "http://", 7) == 0 ||
            strncasecmp(url, "https://", 8) == 0);
}

static int cs_share_shortener_error_is_retryable(CURLcode result,
                                                 long http_code,
                                                 const char *response_text) {
    if (result != CURLE_OK)
        return 1;
    if (http_code == 404 || http_code == 429 || http_code >= 500)
        return 1;
    if (response_text &&
        (cs_share_contains_case_insensitive(response_text, "rate limit") ||
         cs_share_contains_case_insensitive(response_text, "too many") ||
         cs_share_contains_case_insensitive(response_text, "unavailable") ||
         cs_share_contains_case_insensitive(response_text, "maintenance")))
        return 1;
    return 0;
}

static void cs_share_format_shortener_error(const char *response_text,
                                            long http_code,
                                            char *error_message,
                                            size_t error_message_size) {
    const char *message = response_text ? response_text : "";
    while (*message && isspace((unsigned char)*message)) message++;

    if (strncasecmp(message, "Error:", 6) == 0) {
        message += 6;
        while (*message && isspace((unsigned char)*message)) message++;
    }

    if (cs_share_contains_case_insensitive(message, "already short") ||
        cs_share_contains_case_insensitive(message, "shortened url") ||
        cs_share_contains_case_insensitive(message, "short url") ||
        cs_share_contains_case_insensitive(message, "url shortener") ||
        cs_share_contains_case_insensitive(message, "shortening service") ||
        cs_share_contains_case_insensitive(message, "redirect service") ||
        cs_share_contains_case_insensitive(message, "redirect site")) {
        snprintf(error_message, error_message_size,
                 "This URL already appears to be shortened. Use its original destination instead.");
    } else if (http_code == 429 || http_code == 502 ||
               cs_share_contains_case_insensitive(message, "rate limit") ||
               cs_share_contains_case_insensitive(message, "too many")) {
        snprintf(error_message, error_message_size,
                 "The URL shortener is temporarily busy. Please try again in about a minute.");
    } else if (http_code == 503 ||
               cs_share_contains_case_insensitive(message, "unavailable") ||
               cs_share_contains_case_insensitive(message, "maintenance")) {
        snprintf(error_message, error_message_size,
                 "The URL shortener is temporarily unavailable. Please try again later.");
    } else if (http_code == 400 ||
               cs_share_contains_case_insensitive(message, "invalid") ||
               cs_share_contains_case_insensitive(message, "specify a url") ||
               cs_share_contains_case_insensitive(message, "problem with the original")) {
        snprintf(error_message, error_message_size,
                 "This URL could not be shortened. Check that it is complete and valid.");
    } else {
        snprintf(error_message, error_message_size,
                 "This URL could not be shortened. Please check it and try again.");
    }
}

static char *cs_share_shorten_url(CURL *curl, const char *input_url,
                                  char *error_message,
                                  size_t error_message_size) {
    if (!cs_is_valid_url_line(input_url)) {
        snprintf(error_message, error_message_size,
                 "Short links can only be created for valid URL items.");
        return NULL;
    }

    if (!cs_share_is_http_url(input_url)) {
        snprintf(error_message, error_message_size,
                 "Only http:// and https:// URLs can be shortened.");
        return NULL;
    }

    if (cs_share_url_is_our_short_link(input_url)) {
        snprintf(error_message, error_message_size,
                 "This URL is already shortened. There is nothing else to shorten.");
        return NULL;
    }

    char *escaped = curl_easy_escape(curl, input_url, 0);
    if (!escaped) {
        snprintf(error_message, error_message_size,
                 "Cannot shorten URL: insufficient memory.");
        return NULL;
    }

    static const char *const shortener_prefixes[] = {
        CS_SHARE_SHORTEN_PRIMARY_URL,
        CS_SHARE_SHORTEN_FALLBACK1_URL,
        CS_SHARE_SHORTEN_FALLBACK2_URL,
    };

    char *url = NULL;
    size_t escaped_len = strlen(escaped);

    for (size_t i = 0;
         i < sizeof(shortener_prefixes) / sizeof(shortener_prefixes[0]);
         i++) {
        if (!g_running || atomic_load(&g_share_stopping))
            break;

        const char *prefix = shortener_prefixes[i];
        size_t url_len = strlen(prefix) + escaped_len + 1;
        char *full_url = malloc(url_len);
        if (!full_url) {
            snprintf(error_message, error_message_size,
                     "Cannot shorten URL: insufficient memory.");
            break;
        }
        snprintf(full_url, url_len, "%s%s", prefix, escaped);

        CsShareHttpResponse response = {0};
        char curl_error[CURL_ERROR_SIZE];
        cs_share_configure_curl(curl, &response, curl_error);
        curl_easy_setopt(curl, CURLOPT_URL, full_url);

        CURLcode result = curl_easy_perform(curl);
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

        if (result == CURLE_OK && http_code == 200)
            url = cs_share_trim_url_alloc(response.data);

        if (url) {
            free(full_url);
            cs_share_response_reset(&response);
            break;
        }

        if (result != CURLE_OK) {
            snprintf(error_message, error_message_size,
                     "URL shortening failed: %.148s",
                     curl_error[0] ? curl_error : curl_easy_strerror(result));
        } else {
            cs_share_format_shortener_error(response.data, http_code,
                                            error_message,
                                            error_message_size);
        }

        int retryable = cs_share_shortener_error_is_retryable(
            result, http_code, response.data);

        free(full_url);
        cs_share_response_reset(&response);

        if (!retryable)
            break;
    }

    curl_free(escaped);
    return url;
}

#define CS_SHARE_COMBINED_MAX (32U * 1024U * 1024U)

static int cs_share_buffer_append(char **buffer, size_t *length,
                                  size_t *capacity, const char *text,
                                  size_t text_len) {
    if (!buffer || !length || !capacity || (!text && text_len > 0))
        return 0;
    if (*length + text_len + 1 > CS_SHARE_COMBINED_MAX)
        return 0;

    size_t need = *length + text_len + 1;
    if (need > *capacity) {
        size_t new_capacity = *capacity ? *capacity : 1024;
        while (new_capacity < need) {
            if (new_capacity >= CS_SHARE_COMBINED_MAX / 2) {
                new_capacity = CS_SHARE_COMBINED_MAX;
                break;
            }
            new_capacity *= 2;
        }

        char *tmp = realloc(*buffer, new_capacity);
        if (!tmp) return 0;
        *buffer = tmp;
        *capacity = new_capacity;
    }

    if (text_len > 0)
        memcpy(*buffer + *length, text, text_len);
    *length += text_len;
    (*buffer)[*length] = '\0';
    return 1;
}

static int cs_share_add_url(CsShareInput *input, const char *url,
                            size_t url_len) {
    if (!input || !url || url_len == 0 ||
        input->url_count >= CS_SHARE_MAX_ITEMS)
        return 0;

    char **tmp = realloc(input->urls,
                         (input->url_count + 1) * sizeof(input->urls[0]));
    if (!tmp) return 0;
    input->urls = tmp;

    input->urls[input->url_count] = strndup(url, url_len);
    if (!input->urls[input->url_count]) return 0;
    input->url_count++;
    return 1;
}

static int cs_share_add_url_list(CsShareInput *input, const char *text) {
    char *normalized = cs_normalize_url_list_alloc(text, 0);
    if (!normalized) return 0;

    char *saveptr = NULL;
    char *line = strtok_r(normalized, "\n", &saveptr);
    while (line) {
        size_t len = strlen(line);
        if (len > 0 && !cs_share_add_url(input, line, len)) {
            free(normalized);
            return 0;
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(normalized);
    return 1;
}

static void cs_share_input_free(CsShareInput *input) {
    if (!input) return;

    free(input->paste_text);
    input->paste_text = NULL;

    for (size_t i = 0; i < input->url_count; i++)
        free(input->urls[i]);
    free(input->urls);
    input->urls = NULL;
    input->url_count = 0;
}

static int cs_share_load_input(sqlite3 *db, const CsShareJob *job,
                               CsShareInput *input,
                               char *error_message,
                               size_t error_message_size) {
    if (!db || !job || !input || job->item_count == 0 ||
        job->item_count > CS_SHARE_MAX_ITEMS)
        return 0;

    memset(input, 0, sizeof(*input));

    int *types = calloc(job->item_count, sizeof(*types));
    char **values = calloc(job->item_count, sizeof(*values));
    char **mimes = calloc(job->item_count, sizeof(*mimes));
    if (!types || !values || !mimes) {
        snprintf(error_message, error_message_size,
                 "Cannot prepare selected items: insufficient memory.");
        free(types);
        free(values);
        free(mimes);
        return 0;
    }

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT type, text, COALESCE(mime_type, '') "
        "FROM clips WHERE id = ?;",
        -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(error_message, error_message_size,
                 "Cannot read selected items from database.");
        free(types);
        free(values);
        free(mimes);
        return 0;
    }

    int has_text = 0;
    int ok = 1;

    for (uint32_t i = 0; i < job->item_count; i++) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, job->clip_ids[i]);

        if (sqlite3_step(stmt) != SQLITE_ROW) {
            snprintf(error_message, error_message_size,
                     "A selected item no longer exists.");
            ok = 0;
            break;
        }

        types[i] = sqlite3_column_int(stmt, 0);
        const char *value = (const char *)sqlite3_column_text(stmt, 1);
        const char *mime = (const char *)sqlite3_column_text(stmt, 2);

        int supported = types[i] == CS_TYPE_TEXT ||
                        types[i] == CS_TYPE_URL ||
                        (types[i] == CS_TYPE_MULTI &&
                         cs_mime_is_multi_url(mime));
        if (!supported) {
            snprintf(error_message, error_message_size,
                     "Selection contains an unsupported item type.");
            ok = 0;
            break;
        }
        if (!value || !value[0]) {
            snprintf(error_message, error_message_size,
                     "Selection contains an empty item.");
            ok = 0;
            break;
        }

        values[i] = strdup(value);
        mimes[i] = strdup(mime ? mime : "");
        if (!values[i] || !mimes[i]) {
            snprintf(error_message, error_message_size,
                     "Cannot prepare selected items: insufficient memory.");
            ok = 0;
            break;
        }

        if (types[i] == CS_TYPE_TEXT)
            has_text = 1;
    }

    sqlite3_finalize(stmt);

    if (ok && has_text) {
        input->kind = CS_SHARE_INPUT_PASTE;
        size_t length = 0;
        size_t capacity = 0;

        for (uint32_t i = 0; i < job->item_count; i++) {
            char *content = NULL;
            if (types[i] == CS_TYPE_TEXT) {
                content = strdup(values[i]);
            } else {
                content = cs_normalize_url_list_alloc(values[i], 0);
            }

            if (!content) {
                snprintf(error_message, error_message_size,
                         "Cannot normalize selected content.");
                ok = 0;
                break;
            }

            if (i > 0 &&
                !cs_share_buffer_append(&input->paste_text, &length,
                                        &capacity, "\n\n", 2)) {
                free(content);
                ok = 0;
                break;
            }

            if (!cs_share_buffer_append(&input->paste_text, &length,
                                        &capacity, content,
                                        strlen(content))) {
                free(content);
                ok = 0;
                break;
            }
            free(content);
        }

        if (!ok && !error_message[0]) {
            snprintf(error_message, error_message_size,
                     "Combined content is too large to share.");
        }
    } else if (ok) {
        input->kind = CS_SHARE_INPUT_URLS;
        for (uint32_t i = 0; i < job->item_count; i++) {
            if (!cs_share_add_url_list(input, values[i])) {
                snprintf(error_message, error_message_size,
                         "Cannot prepare URL selection or too many URLs were selected.");
                ok = 0;
                break;
            }
        }

        if (ok && input->url_count == 0) {
            snprintf(error_message, error_message_size,
                     "No valid URL was found in the selection.");
            ok = 0;
        }
    }

    for (uint32_t i = 0; i < job->item_count; i++) {
        free(values[i]);
        free(mimes[i]);
    }
    free(types);
    free(values);
    free(mimes);

    if (!ok)
        cs_share_input_free(input);
    return ok;
}

static char *cs_share_load_qr_payload(sqlite3 *db,
                                      const CsShareJob *job,
                                      char *error_message,
                                      size_t error_message_size) {
    if (!db || !job || job->item_count == 0 ||
        job->item_count > CS_SHARE_MAX_ITEMS)
        return NULL;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT type, text, COALESCE(mime_type, '') "
        "FROM clips WHERE id = ?;",
        -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(error_message, error_message_size,
                 "Cannot read selected items from database.");
        return NULL;
    }

    char *payload = NULL;
    size_t length = 0;
    size_t capacity = 0;
    int ok = 1;

    for (uint32_t i = 0; i < job->item_count; i++) {
        sqlite3_reset(stmt);
        sqlite3_clear_bindings(stmt);
        sqlite3_bind_int64(stmt, 1, job->clip_ids[i]);

        if (sqlite3_step(stmt) != SQLITE_ROW) {
            snprintf(error_message, error_message_size,
                     "A selected item no longer exists.");
            ok = 0;
            break;
        }

        int type = sqlite3_column_int(stmt, 0);
        const char *value = (const char *)sqlite3_column_text(stmt, 1);

        int supported = type == CS_TYPE_TEXT || type == CS_TYPE_URL;
        if (!supported) {
            snprintf(error_message, error_message_size,
                     "QR codes support only TEXT and URL items. "
                     "Open URL MULTI and choose one URL.");
            ok = 0;
            break;
        }
        if (job->item_count > 1 && type == CS_TYPE_URL) {
            snprintf(error_message, error_message_size,
                     "Multiple-item QR codes support TEXT items only.");
            ok = 0;
            break;
        }
        if (!value || !value[0]) {
            snprintf(error_message, error_message_size,
                     "Selection contains an empty item.");
            ok = 0;
            break;
        }

        char *content = type == CS_TYPE_TEXT
            ? strdup(value)
            : cs_normalize_url_list_alloc(value, 0);
        if (!content) {
            snprintf(error_message, error_message_size,
                     "Cannot normalize selected QR content.");
            ok = 0;
            break;
        }

        if (i > 0 &&
            !cs_share_buffer_append(&payload, &length, &capacity,
                                    "\n\n", 2)) {
            free(content);
            ok = 0;
            break;
        }

        if (!cs_share_buffer_append(&payload, &length, &capacity,
                                    content, strlen(content))) {
            free(content);
            ok = 0;
            break;
        }
        free(content);
    }

    sqlite3_finalize(stmt);

    if (!ok) {
        if (!error_message[0]) {
            snprintf(error_message, error_message_size,
                     "Combined content is too large to prepare as QR.");
        }
        free(payload);
        return NULL;
    }

    if (!payload || !payload[0]) {
        free(payload);
        snprintf(error_message, error_message_size,
                 "No QR-compatible content was found.");
        return NULL;
    }

    return payload;
}

static char *cs_qr_svg_create(const char *payload,
                              size_t *svg_len_out,
                              char *level_out,
                              size_t level_out_size,
                              int *modules_out,
                              char *error_message,
                              size_t error_message_size) {
    if (svg_len_out) *svg_len_out = 0;
    if (modules_out) *modules_out = 0;
    if (level_out && level_out_size > 0) level_out[0] = '\0';

    if (!payload || !payload[0]) {
        snprintf(error_message, error_message_size,
                 "Cannot generate a QR code from empty content.");
        return NULL;
    }

    size_t payload_len = strlen(payload);
    if (payload_len > INT_MAX) {
        snprintf(error_message, error_message_size,
                 "Content is too large for a QR code.");
        return NULL;
    }

    static const struct {
        QRecLevel level;
        const char *name;
    } levels[] = {
        { QR_ECLEVEL_H, "H" },
        { QR_ECLEVEL_Q, "Q" },
        { QR_ECLEVEL_M, "M" },
        { QR_ECLEVEL_L, "L" },
    };

    QRcode *qr = NULL;
    const char *selected_level = NULL;
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        errno = 0;
        qr = QRcode_encodeData((int)payload_len,
                               (const unsigned char *)payload,
                               0, levels[i].level);
        if (qr) {
            selected_level = levels[i].name;
            break;
        }
    }

    if (!qr) {
        snprintf(error_message, error_message_size,
                 "Content is too large for one QR code. Shorten or split it.");
        return NULL;
    }

    const int quiet_zone = 4;
    const int canvas = qr->width + quiet_zone * 2;
    char *svg = NULL;
    size_t length = 0;
    size_t capacity = 0;
    char part[1024];

    int n = snprintf(part, sizeof(part),
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<svg xmlns=\"http://www.w3.org/2000/svg\" "
        "width=\"1024\" height=\"1024\" viewBox=\"0 0 %d %d\" "
        "preserveAspectRatio=\"xMidYMid meet\" "
        "shape-rendering=\"crispEdges\" role=\"img\" "
        "aria-label=\"QR code\">\n"
        "<title>clipstar QR Code</title>\n"
        "<rect width=\"%d\" height=\"%d\" fill=\"#fff\"/>\n"
        "<path fill=\"#000\" d=\"",
        canvas, canvas, canvas, canvas);

    if (n < 0 || (size_t)n >= sizeof(part) ||
        !cs_share_buffer_append(&svg, &length, &capacity,
                                part, (size_t)n)) {
        QRcode_free(qr);
        free(svg);
        snprintf(error_message, error_message_size,
                 "Cannot allocate the SVG QR code.");
        return NULL;
    }

    for (int y = 0; y < qr->width; y++) {
        for (int x = 0; x < qr->width; x++) {
            size_t index = (size_t)y * (size_t)qr->width + (size_t)x;
            if ((qr->data[index] & 1U) == 0)
                continue;

            n = snprintf(part, sizeof(part), "M%d %dh1v1h-1z",
                         x + quiet_zone, y + quiet_zone);
            if (n < 0 || (size_t)n >= sizeof(part) ||
                !cs_share_buffer_append(&svg, &length, &capacity,
                                        part, (size_t)n)) {
                QRcode_free(qr);
                free(svg);
                snprintf(error_message, error_message_size,
                         "Cannot allocate the SVG QR modules.");
                return NULL;
            }
        }
    }

    static const char svg_end[] = "\"/>\n</svg>\n";
    if (!cs_share_buffer_append(&svg, &length, &capacity,
                                svg_end, sizeof(svg_end) - 1)) {
        QRcode_free(qr);
        free(svg);
        snprintf(error_message, error_message_size,
                 "Cannot finish the SVG QR code.");
        return NULL;
    }

    if (svg_len_out) *svg_len_out = length;
    if (modules_out) *modules_out = qr->width;
    if (level_out && level_out_size > 0)
        snprintf(level_out, level_out_size, "%s", selected_level);

    QRcode_free(qr);
    return svg;
}

static char *cs_share_shorten_all(CURL *curl, const CsShareInput *input,
                                  char *error_message,
                                  size_t error_message_size) {
    if (!input || input->url_count == 0) return NULL;

    char *result = NULL;
    size_t length = 0;
    size_t capacity = 0;

    for (size_t i = 0; i < input->url_count; i++) {
        if (!g_running || atomic_load(&g_share_stopping)) {
            free(result);
            return NULL;
        }

        char one_error[CS_SHARE_MESSAGE_LEN] = {0};
        char *short_url = cs_share_shorten_url(curl, input->urls[i],
                                               one_error,
                                               sizeof(one_error));
        if (!short_url) {
            if (input->url_count == 1) {
                snprintf(error_message, error_message_size, "%s",
                         one_error[0] ? one_error : "URL shortening failed.");
            } else {
                snprintf(error_message, error_message_size,
                         "URL %zu/%zu failed: %.130s",
                         i + 1, input->url_count,
                         one_error[0] ? one_error : "unknown error");
            }
            free(result);
            return NULL;
        }

        if (i > 0 &&
            !cs_share_buffer_append(&result, &length, &capacity, "\n", 1)) {
            free(short_url);
            free(result);
            snprintf(error_message, error_message_size,
                     "Cannot store shortened URLs: insufficient memory.");
            return NULL;
        }

        if (!cs_share_buffer_append(&result, &length, &capacity,
                                    short_url, strlen(short_url))) {
            free(short_url);
            free(result);
            snprintf(error_message, error_message_size,
                     "Cannot store shortened URLs: insufficient memory.");
            return NULL;
        }
        free(short_url);
    }

    return result;
}

static void *cs_share_worker_main(void *userdata) {
    (void)userdata;

    sqlite3 *db = g_share_db;
    CURL *curl = g_share_curl;
    int64_t last_paste_ms = 0;

    while (1) {
        pthread_mutex_lock(&g_share_mutex);
        while (!g_share_has_job && !atomic_load(&g_share_stopping))
            pthread_cond_wait(&g_share_cond, &g_share_mutex);

        if (atomic_load(&g_share_stopping)) {
            pthread_mutex_unlock(&g_share_mutex);
            break;
        }

        CsShareJob job = g_share_job;
        g_share_has_job = 0;
        pthread_mutex_unlock(&g_share_mutex);

        char error_message[CS_SHARE_MESSAGE_LEN] = {0};
        char final_message[CS_SHARE_MESSAGE_LEN] = {0};
        char *result_text = NULL;
        int64_t result_clip_id = -1;
        int success = 0;

        if (job.operation == CS_SHARE_OP_GENERATE ||
            job.operation == CS_SHARE_OP_GENERATE_INLINE) {
            CsShareInput input;
            memset(&input, 0, sizeof(input));
            int loaded = 0;

            if (job.operation == CS_SHARE_OP_GENERATE_INLINE) {
                if (job.payload_size > 0 &&
                    job.payload_size <= CS_SHARE_INLINE_MAX &&
                    job.inline_payload[0] &&
                    cs_is_valid_url_line(job.inline_payload)) {
                    input.kind = CS_SHARE_INPUT_URLS;
                    input.urls = calloc(1, sizeof(*input.urls));
                    if (input.urls) {
                        input.urls[0] = strdup(job.inline_payload);
                        if (input.urls[0]) {
                            input.url_count = 1;
                            loaded = 1;
                        } else {
                            free(input.urls);
                            input.urls = NULL;
                        }
                    }

                    if (!loaded) {
                        snprintf(error_message, sizeof(error_message),
                                 "Cannot prepare URL: insufficient memory.");
                    }
                } else {
                    snprintf(error_message, sizeof(error_message),
                             "Inline share request contains no valid URL.");
                }
            } else {
                loaded = cs_share_load_input(db, &job, &input,
                                             error_message,
                                             sizeof(error_message));
            }

            int64_t expires_at = 0;
            int is_multi_url = 0;

            if (loaded && input.kind == CS_SHARE_INPUT_PASTE) {
                struct timespec now_ts;
                clock_gettime(CLOCK_MONOTONIC, &now_ts);
                int64_t now_ms = (int64_t)now_ts.tv_sec * 1000 +
                                 now_ts.tv_nsec / 1000000;
                int64_t remaining = 1000 - (now_ms - last_paste_ms);
                if (last_paste_ms > 0 && remaining > 0) {
                    struct timespec delay = {
                        .tv_sec = remaining / 1000,
                        .tv_nsec = (remaining % 1000) * 1000000L,
                    };
                    nanosleep(&delay, NULL);
                }

                result_text = cs_share_create_paste(curl, input.paste_text,
                                                    &expires_at,
                                                    error_message,
                                                    sizeof(error_message));
                clock_gettime(CLOCK_MONOTONIC, &now_ts);
                last_paste_ms = (int64_t)now_ts.tv_sec * 1000 +
                                now_ts.tv_nsec / 1000000;
            } else if (loaded) {
                result_text = cs_share_shorten_all(curl, &input,
                                                   error_message,
                                                   sizeof(error_message));
                is_multi_url = input.url_count > 1;
            }

            if (atomic_load(&g_share_stopping) || !g_running) {
                if (loaded) cs_share_input_free(&input);
                free(result_text);
                break;
            }

            if (result_text) {
                int guard_ready = cs_share_prepare_generated_guard(
                    db, result_text, expires_at, is_multi_url);

                if (!guard_ready) {
                    snprintf(final_message, sizeof(final_message),
                             "Link created, but its clipstar metadata could not be saved.");
                } else if (cs_share_clipboard_pipe(result_text)) {
                    success = 1;
                    result_clip_id = cs_share_store_generated_text_clip(
                        db, result_text, expires_at, is_multi_url);
                    if (result_clip_id <= 0) {
                        snprintf(final_message, sizeof(final_message),
                                 "Link ready and copied; its history item is still synchronizing.");
                    } else if (loaded && input.kind == CS_SHARE_INPUT_PASTE) {
                        snprintf(final_message, sizeof(final_message),
                                 "Paste link ready, copied, and set to expire in 7 days.");
                    } else if (loaded && input.url_count > 1) {
                        snprintf(final_message, sizeof(final_message),
                                 "%zu shortened URLs ready and copied to clipboard.",
                                 input.url_count);
                    } else {
                        snprintf(final_message, sizeof(final_message),
                                 "Short URL ready and copied to clipboard.");
                    }
                } else {
                    cs_share_clear_generated_guard(db, result_text,
                                                   is_multi_url);
                    snprintf(final_message, sizeof(final_message),
                             "Link created, but clipboard copy failed: %.120s",
                             result_text);
                }
            } else {
                snprintf(final_message, sizeof(final_message), "%s",
                         error_message[0]
                             ? error_message
                             : "Sharing failed for an unknown reason.");
            }

            if (loaded) cs_share_input_free(&input);
        } else if (job.operation == CS_SHARE_OP_QR_CODE ||
                   job.operation == CS_SHARE_OP_QR_INLINE) {
            char *qr_payload = NULL;
            if (job.operation == CS_SHARE_OP_QR_INLINE) {
                if (job.payload_size > 0 &&
                    job.payload_size <= CS_QR_INLINE_MAX &&
                    job.inline_payload[0]) {
                    qr_payload = strdup(job.inline_payload);
                } else {
                    snprintf(error_message, sizeof(error_message),
                             "Inline QR request contains no valid URL.");
                }
            } else {
                qr_payload = cs_share_load_qr_payload(
                    db, &job, error_message, sizeof(error_message));
            }
            char *svg = NULL;
            size_t svg_len = 0;
            char correction_level[8] = {0};
            int modules = 0;

            if (qr_payload) {
                svg = cs_qr_svg_create(qr_payload, &svg_len,
                                       correction_level,
                                       sizeof(correction_level),
                                       &modules,
                                       error_message,
                                       sizeof(error_message));
            }

            if (atomic_load(&g_share_stopping) || !g_running) {
                free(qr_payload);
                free(svg);
                break;
            }

            if (svg && cs_share_clipboard_pipe_data(
                           svg, svg_len, "image/svg+xml")) {
                success = 1;
                result_clip_id = cs_share_wait_for_image_clip(
                    db, svg, svg_len, 3000);
                if (result_clip_id > 0) {
                    snprintf(final_message, sizeof(final_message),
                             "SVG QR code ready and copied as an IMAGE "
                             "(%s correction, %dx%d modules).",
                             correction_level, modules, modules);
                } else {
                    snprintf(final_message, sizeof(final_message),
                             "SVG QR code copied; its IMAGE history item is still synchronizing.");
                }
            } else if (svg) {
                snprintf(final_message, sizeof(final_message),
                         "QR code created, but copying the SVG image failed.");
            } else {
                snprintf(final_message, sizeof(final_message), "%s",
                         error_message[0]
                             ? error_message
                             : "QR code generation failed for an unknown reason.");
            }

            free(qr_payload);
            free(svg);
        } else {
            snprintf(final_message, sizeof(final_message),
                     "Unsupported background operation.");
        }

        int64_t event_id = -1;
        for (int attempt = 0; attempt < 3 && event_id < 0; attempt++) {
            event_id = cs_share_publish_result(db, success,
                                               final_message,
                                               result_text,
                                               result_clip_id);
            if (event_id < 0) {
                struct timespec retry = {
                    .tv_sec = 0,
                    .tv_nsec = 50 * 1000000L,
                };
                nanosleep(&retry, NULL);
            }
        }
        if (event_id >= 0) {
            cs_share_deliver_result(db, event_id, success, final_message);
        } else {
            LOG("could not publish background result to app_state");
            char tui_lock[320];
            snprintf(tui_lock, sizeof(tui_lock), "%s/clipstar.lock",
                     g_lock_dir);
            if (!cs_instance_lock_is_held(tui_lock))
                cs_share_notify(success, final_message);
        }

        free(result_text);

        pthread_mutex_lock(&g_share_mutex);
        g_share_busy = 0;
        pthread_mutex_unlock(&g_share_mutex);
    }

    return NULL;
}

static void *cs_share_server_main(void *userdata) {
    (void)userdata;

    while (!atomic_load(&g_share_stopping) && g_running) {
        struct pollfd pfd = {
            .fd = g_share_listen_fd,
            .events = POLLIN,
        };

        int ready = poll(&pfd, 1, 200);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ready == 0 || !(pfd.revents & POLLIN)) continue;

        int client = accept(g_share_listen_fd, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR) continue;
            if (atomic_load(&g_share_stopping)) break;
            continue;
        }

        struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        CsShareRequest request;
        CsShareReply reply;
        int64_t *clip_ids = NULL;
        char inline_payload[CS_SHARE_INLINE_MAX + 1U];
        memset(&request, 0, sizeof(request));
        memset(inline_payload, 0, sizeof(inline_payload));

        if (!cs_share_read_full(client, &request, sizeof(request))) {
            cs_share_reply_set(&reply, CS_SHARE_REPLY_ERROR,
                               "Invalid sharing request.");
        } else {
            int id_request = request.operation == CS_SHARE_OP_GENERATE ||
                             request.operation == CS_SHARE_OP_QR_CODE;
            int inline_request = request.operation == CS_SHARE_OP_QR_INLINE ||
                                 request.operation == CS_SHARE_OP_GENERATE_INLINE;
            int valid_shape =
                (id_request &&
                 request.item_count > 0 &&
                 request.item_count <= CS_SHARE_MAX_ITEMS &&
                 request.payload_size == 0) ||
                (inline_request &&
                 request.item_count == 0 &&
                 request.payload_size > 0 &&
                 request.payload_size <= CS_SHARE_INLINE_MAX);

            if (request.version != CS_SHARE_PROTOCOL_VERSION ||
                (!id_request && !inline_request) || !valid_shape) {
                cs_share_reply_set(&reply, CS_SHARE_REPLY_INVALID,
                                   "Unsupported background request.");
            } else if (id_request) {
                clip_ids = calloc(request.item_count, sizeof(*clip_ids));
                if (!clip_ids) {
                    cs_share_reply_set(&reply, CS_SHARE_REPLY_ERROR,
                                       "Cannot receive sharing request.");
                } else if (!cs_share_read_full(
                               client, clip_ids,
                               (size_t)request.item_count * sizeof(*clip_ids))) {
                    cs_share_reply_set(&reply, CS_SHARE_REPLY_ERROR,
                                       "Incomplete sharing request.");
                } else {
                    int valid_ids = 1;
                    for (uint32_t i = 0; i < request.item_count; i++) {
                        if (clip_ids[i] <= 0) {
                            valid_ids = 0;
                            break;
                        }
                    }

                    if (!valid_ids) {
                        cs_share_reply_set(&reply, CS_SHARE_REPLY_INVALID,
                                           "Sharing request contains an invalid item.");
                    } else {
                        pthread_mutex_lock(&g_share_mutex);
                        if (g_share_busy || atomic_load(&g_share_stopping)) {
                            cs_share_reply_set(&reply, CS_SHARE_REPLY_BUSY,
                                               "A background request is already running.");
                        } else {
                            memset(&g_share_job, 0, sizeof(g_share_job));
                            g_share_job.operation = request.operation;
                            g_share_job.item_count = request.item_count;
                            memcpy(g_share_job.clip_ids, clip_ids,
                                   (size_t)request.item_count * sizeof(*clip_ids));
                            g_share_has_job = 1;
                            g_share_busy = 1;
                            pthread_cond_signal(&g_share_cond);
                            cs_share_reply_set(&reply, CS_SHARE_REPLY_ACCEPTED,
                                               "Background request accepted.");
                        }
                        pthread_mutex_unlock(&g_share_mutex);
                    }
                }
            } else if (!cs_share_read_full(client, inline_payload,
                                           request.payload_size)) {
                cs_share_reply_set(&reply, CS_SHARE_REPLY_ERROR,
                                   request.operation == CS_SHARE_OP_QR_INLINE
                                       ? "Incomplete inline QR request."
                                       : "Incomplete inline share request.");
            } else {
                inline_payload[request.payload_size] = '\0';

                if (strlen(inline_payload) != request.payload_size ||
                    !cs_is_valid_url_line(inline_payload)) {
                    cs_share_reply_set(&reply, CS_SHARE_REPLY_INVALID,
                                       request.operation == CS_SHARE_OP_QR_INLINE
                                           ? "Inline QR request must contain one valid URL."
                                           : "Inline share request must contain one valid URL.");
                } else {
                    pthread_mutex_lock(&g_share_mutex);
                    if (g_share_busy || atomic_load(&g_share_stopping)) {
                        cs_share_reply_set(&reply, CS_SHARE_REPLY_BUSY,
                                           "A background request is already running.");
                    } else {
                        memset(&g_share_job, 0, sizeof(g_share_job));
                        g_share_job.operation = request.operation;
                        g_share_job.payload_size = request.payload_size;
                        memcpy(g_share_job.inline_payload, inline_payload,
                               request.payload_size + 1U);
                        g_share_has_job = 1;
                        g_share_busy = 1;
                        pthread_cond_signal(&g_share_cond);
                        cs_share_reply_set(&reply, CS_SHARE_REPLY_ACCEPTED,
                                           "Background request accepted.");
                    }
                    pthread_mutex_unlock(&g_share_mutex);
                }
            }
        }

        free(clip_ids);

        cs_share_write_full(client, &reply, sizeof(reply));
        close(client);
    }

    return NULL;
}

static int cs_share_service_start(void) {
    g_share_db = NULL;
    g_share_curl = NULL;

    if (sqlite3_open_v2(g_db_path, &g_share_db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, NULL) != SQLITE_OK) {
        LOG("sharing service cannot open database: %s",
            g_share_db ? sqlite3_errmsg(g_share_db) : "unknown error");
        if (g_share_db) sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    sqlite3_busy_timeout(g_share_db, 3000);
    cs_db_ensure_app_state(g_share_db);
    cs_db_ensure_link_metadata(g_share_db);

    g_share_curl = curl_easy_init();
    if (!g_share_curl) {
        LOG("sharing service cannot initialize libcurl easy handle");
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }

    cs_share_socket_path(g_share_socket_path, sizeof(g_share_socket_path));
    if (!g_share_socket_path[0]) {
        LOG("sharing socket path is unavailable");
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    unlink(g_share_socket_path);

    g_share_listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (g_share_listen_fd < 0) {
        LOG("cannot create sharing socket: %s", strerror(errno));
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_share_socket_path) >= sizeof(addr.sun_path)) {
        LOG("sharing socket path is too long: %s", g_share_socket_path);
        close(g_share_listen_fd);
        g_share_listen_fd = -1;
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_share_socket_path);

    if (bind(g_share_listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG("cannot bind sharing socket %s: %s",
            g_share_socket_path, strerror(errno));
        close(g_share_listen_fd);
        g_share_listen_fd = -1;
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    chmod(g_share_socket_path, 0600);

    if (listen(g_share_listen_fd, 4) < 0) {
        LOG("cannot listen on sharing socket: %s", strerror(errno));
        close(g_share_listen_fd);
        g_share_listen_fd = -1;
        unlink(g_share_socket_path);
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }

    atomic_store(&g_share_stopping, 0);
    g_share_busy = 0;
    g_share_has_job = 0;

    if (pthread_create(&g_share_worker_thread, NULL,
                       cs_share_worker_main, NULL) != 0) {
        LOG("cannot start sharing worker thread");
        close(g_share_listen_fd);
        g_share_listen_fd = -1;
        unlink(g_share_socket_path);
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    g_share_worker_started = 1;

    if (pthread_create(&g_share_server_thread, NULL,
                       cs_share_server_main, NULL) != 0) {
        LOG("cannot start sharing socket thread");
        pthread_mutex_lock(&g_share_mutex);
        atomic_store(&g_share_stopping, 1);
        pthread_cond_broadcast(&g_share_cond);
        pthread_mutex_unlock(&g_share_mutex);
        pthread_join(g_share_worker_thread, NULL);
        g_share_worker_started = 0;
        close(g_share_listen_fd);
        g_share_listen_fd = -1;
        unlink(g_share_socket_path);
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
        sqlite3_close(g_share_db);
        g_share_db = NULL;
        return 0;
    }
    g_share_server_started = 1;

    LOG("sharing service listening on %s", g_share_socket_path);
    return 1;
}

static void cs_share_service_stop(void) {
    pthread_mutex_lock(&g_share_mutex);
    atomic_store(&g_share_stopping, 1);
    pthread_cond_broadcast(&g_share_cond);
    pthread_mutex_unlock(&g_share_mutex);

    int listen_fd = g_share_listen_fd;
    if (listen_fd >= 0)
        close(listen_fd);

    if (g_share_server_started) {
        pthread_join(g_share_server_thread, NULL);
        g_share_server_started = 0;
    }
    g_share_listen_fd = -1;
    if (g_share_worker_started) {
        pthread_join(g_share_worker_thread, NULL);
        g_share_worker_started = 0;
    }

    if (g_share_socket_path[0])
        unlink(g_share_socket_path);

    if (g_share_curl) {
        curl_easy_cleanup(g_share_curl);
        g_share_curl = NULL;
    }
    if (g_share_db) {
        sqlite3_close(g_share_db);
        g_share_db = NULL;
    }
}


static int cs_append_text_line(char **out, size_t *out_len, size_t *out_cap,
                               const char *line) {
    if (!out || !out_len || !out_cap || !line) return 0;

    size_t len = strlen(line);
    size_t need = *out_len + len + 2;

    if (need > *out_cap) {
        size_t new_cap = (*out_cap > 0) ? *out_cap : 128;
        while (new_cap < need)
            new_cap *= 2;

        char *tmp = realloc(*out, new_cap);
        if (!tmp) return 0;

        *out = tmp;
        *out_cap = new_cap;
    }

    if (*out_len > 0)
        (*out)[(*out_len)++] = '\n';

    memcpy(*out + *out_len, line, len);
    *out_len += len;
    (*out)[*out_len] = '\0';

    return 1;
}

static void cs_strip_trailing_slashes(char *s);

static int cs_is_file_payload_header_line_daemon(const char *line) {
    if (!line) return 0;

    return strcmp(line, "copy") == 0 ||
           strcmp(line, "cut") == 0 ||
           strcmp(line, "x-special/nautilus-clipboard") == 0 ||
           strcmp(line, "x-special/gnome-copied-files") == 0;
}

static char *cs_plain_file_paths_from_clipboard_text_alloc(const char *text,
                                                           size_t len,
                                                           int strict) {
    if (!text || len == 0) return NULL;

    char *copy = strndup(text, len);
    if (!copy) return NULL;

    char *out = NULL;
    size_t out_len = 0;
    size_t out_cap = 0;
    int count = 0;
    int failed = 0;

    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);
    while (line) {
        char *trimmed = cs_trim_ascii_in_place(line);

        if (!trimmed || !trimmed[0] || trimmed[0] == '#' ||
            cs_is_file_payload_header_line_daemon(trimmed)) {
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        const char *src = NULL;
        int is_uri = 0;
        if (strncmp(trimmed, "file://localhost/", 17) == 0) {
            src = trimmed + strlen("file://localhost");
            is_uri = 1;
        } else if (strncmp(trimmed, "file://", 7) == 0) {
            src = trimmed + 7;
            is_uri = 1;
        } else if (trimmed[0] == '/') {
            src = trimmed;
        }

        if (!src || !src[0]) {
            if (strict) { failed = 1; break; }
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        char decoded[4096];
        if (is_uri) {
            cs_percent_decode(src, decoded, sizeof(decoded));
        } else {
            snprintf(decoded, sizeof(decoded), "%s", src);
        }

        if (!decoded[0]) {
            if (strict) { failed = 1; break; }
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        cs_strip_trailing_slashes(decoded);

        if (!cs_append_text_line(&out, &out_len, &out_cap, decoded)) {
            failed = 1;
            break;
        }

        count++;
        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);

    if (failed || count == 0) {
        free(out);
        return NULL;
    }

    return out;
}

static void cs_strip_trailing_slashes(char *s) {
    if (!s) return;

    size_t len = strlen(s);
    while (len > 1 && s[len - 1] == '/')
        s[--len] = '\0';
}

static int cs_path_list_single_matches_guard(const char *paths,
                                               const char *guard_paths) {
    if (!paths || !guard_paths || !guard_paths[0]) return 0;
    if (strchr(paths, '\n') != NULL) return 0;

    char *path_copy = strdup(paths);
    char *guards_copy = strdup(guard_paths);
    if (!path_copy || !guards_copy) {
        free(path_copy);
        free(guards_copy);
        return 0;
    }

    cs_strip_trailing_slashes(path_copy);

    int same = 0;
    char *saveptr = NULL;
    char *guard = strtok_r(guards_copy, "\n", &saveptr);
    while (guard) {
        char *trimmed = cs_trim_ascii_in_place(guard);
        if (trimmed && trimmed[0]) {
            cs_strip_trailing_slashes(trimmed);
            if (strcmp(path_copy, trimmed) == 0) {
                same = 1;
                break;
            }
        }
        guard = strtok_r(NULL, "\n", &saveptr);
    }

    free(path_copy);
    free(guards_copy);
    return same;
}

static char *cs_app_state_get_alloc(const char *key) {
    if (!g_db || !key) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *value = NULL;

    if (sqlite3_prepare_v2(g_db,
        "SELECT value FROM app_state WHERE key = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);

        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *v = (const char *)sqlite3_column_text(stmt, 0);
            if (v) value = strdup(v);
        }

        sqlite3_finalize(stmt);
    }

    return value;
}

static void cs_clear_edited_text_guard(void)
{
    if (!g_db) return;

    sqlite3_exec(g_db,
        "DELETE FROM app_state WHERE key IN "
        "('edited_text_guard_text', 'edited_text_guard_id', "
        " 'edited_text_guard_time');",
        NULL, NULL, NULL);
}

static int cs_take_edited_text_guard(const char *text, size_t len,
                                     int64_t *clip_id_out)
{
    if (clip_id_out) *clip_id_out = -1;
    if (!g_db || !text || len == 0) return 0;

    char *guard_text = cs_app_state_get_alloc("edited_text_guard_text");
    char *guard_id = cs_app_state_get_alloc("edited_text_guard_id");
    char *guard_time = cs_app_state_get_alloc("edited_text_guard_time");

    if (!guard_text && !guard_id && !guard_time)
        return 0;

    char *captured = strndup(text, len);
    int matched = 0;
    int64_t id = guard_id ? (int64_t)strtoll(guard_id, NULL, 10) : -1;
    int64_t then = guard_time ? (int64_t)strtoll(guard_time, NULL, 10) : 0;
    int64_t now = (int64_t)time(NULL);

    if (captured && guard_text && id >= 0 && then > 0 &&
        now >= then && now - then <= CS_EDITED_TEXT_GUARD_SEC &&
        strcmp(captured, guard_text) == 0) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(g_db,
            "SELECT 1 FROM clips WHERE id = ? AND text = ? "
            "AND type IN (?, ?, ?);",
            -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, id);
            sqlite3_bind_text(stmt, 2, captured, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 3, CS_TYPE_TEXT);
            sqlite3_bind_int(stmt, 4, CS_TYPE_URL);
            sqlite3_bind_int(stmt, 5, CS_TYPE_MULTI);
            matched = sqlite3_step(stmt) == SQLITE_ROW;
            sqlite3_finalize(stmt);
        }
    }

    cs_clear_edited_text_guard();
    free(captured);
    free(guard_text);
    free(guard_id);
    free(guard_time);

    if (matched && clip_id_out)
        *clip_id_out = id;
    return matched;
}

static void cs_clear_multi_url_guard(void) {
    if (!g_db) return;

    sqlite3_exec(g_db,
        "DELETE FROM app_state WHERE key IN "
        "('multi_url_guard_text', 'multi_url_guard_time');",
        NULL, NULL, NULL);
}

static int cs_take_multi_url_guard(const char *normalized_urls) {
    if (!normalized_urls || !normalized_urls[0] || !g_db)
        return 0;

    char *guard_text = cs_app_state_get_alloc("multi_url_guard_text");
    char *guard_time = cs_app_state_get_alloc("multi_url_guard_time");
    int matched = 0;

    if (guard_text && guard_time && guard_time[0]) {
        int64_t then = (int64_t)strtoll(guard_time, NULL, 10);
        int64_t now = (int64_t)time(NULL);

        if (then > 0 && now >= then &&
            now - then <= CS_MULTI_URL_GUARD_SEC &&
            strcmp(guard_text, normalized_urls) == 0) {
            matched = 1;
        }

        if (matched || then <= 0 || now < then ||
            now - then > CS_MULTI_URL_GUARD_SEC) {
            cs_clear_multi_url_guard();
        }
    }

    free(guard_text);
    free(guard_time);
    return matched;
}

static void cs_clear_generated_link_guard(void) {
    if (!g_db) return;

    sqlite3_exec(g_db,
        "DELETE FROM app_state WHERE key IN "
        "('generated_link_guard_text', 'generated_link_guard_time', "
        " 'generated_link_guard_expires_at');",
        NULL, NULL, NULL);
}

static int cs_take_generated_link_guard(const char *text,
                                        int64_t *expires_at_out) {
    if (!text || !text[0] || !g_db) return 0;

    char *guard_text = cs_app_state_get_alloc("generated_link_guard_text");
    char *guard_time = cs_app_state_get_alloc("generated_link_guard_time");
    char *guard_expires =
        cs_app_state_get_alloc("generated_link_guard_expires_at");

    int matched = 0;
    int should_clear = 0;

    if (guard_text && guard_time && guard_time[0]) {
        int64_t then = (int64_t)strtoll(guard_time, NULL, 10);
        int64_t now = (int64_t)time(NULL);

        if (then > 0 && now >= then &&
            now - then <= CS_GENERATED_LINK_GUARD_SEC &&
            strcmp(guard_text, text) == 0) {
            matched = 1;
            should_clear = 1;
            if (expires_at_out && guard_expires && guard_expires[0])
                *expires_at_out = (int64_t)strtoll(guard_expires, NULL, 10);
        } else if (then <= 0 || now < then ||
                   now - then > CS_GENERATED_LINK_GUARD_SEC) {
            should_clear = 1;
        }
    }

    if (should_clear)
        cs_clear_generated_link_guard();

    free(guard_text);
    free(guard_time);
    free(guard_expires);
    return matched;
}

static int cs_text_matches_opened_path_guard(const char *text, size_t len) {
    if (!text || len == 0 || !g_db)
        return 0;

    char *text_paths = cs_plain_file_paths_from_clipboard_text_alloc(text, len, 1);
    if (!text_paths)
        return 0;

    char *guard_path = cs_app_state_get_alloc("opened_path_guard");
    char *guard_time = cs_app_state_get_alloc("opened_path_guard_time");

    int same = 0;
    if (guard_path && guard_path[0] && guard_time && guard_time[0]) {
        int64_t then = (int64_t)strtoll(guard_time, NULL, 10);
        int64_t now = (int64_t)time(NULL);

        if (then > 0 && now >= then &&
            now - then <= CS_OPENED_PATH_TEXT_GUARD_SEC) {
            same = cs_path_list_single_matches_guard(text_paths, guard_path);
        }
    }

    free(text_paths);
    free(guard_path);
    free(guard_time);
    return same;
}

static int cs_clip_is_file_item(int64_t clip_id) {
    if (!g_db || clip_id < 0) return 0;

    sqlite3_stmt *stmt = NULL;
    int is_file = 0;
    if (sqlite3_prepare_v2(g_db,
        "SELECT type, COALESCE(mime_type, '') FROM clips WHERE id = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, clip_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            int type = sqlite3_column_int(stmt, 0);
            const char *mime = (const char *)sqlite3_column_text(stmt, 1);
            if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER ||
                (type == CS_TYPE_MULTI && !cs_mime_is_multi_url(mime))) {
                is_file = 1;
            }
        }
        sqlite3_finalize(stmt);
    }
    return is_file;
}

static char *cs_clip_get_file_paths_alloc(int64_t clip_id) {
    if (!g_db || clip_id < 0) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *paths = NULL;
    if (sqlite3_prepare_v2(g_db,
        "SELECT type, COALESCE(mime_type, ''), COALESCE(text, '') "
        "FROM clips WHERE id = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, clip_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            int type = sqlite3_column_int(stmt, 0);
            const char *mime = (const char *)sqlite3_column_text(stmt, 1);
            const char *text = (const char *)sqlite3_column_text(stmt, 2);
            if (text && text[0] &&
                (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER ||
                 (type == CS_TYPE_MULTI && !cs_mime_is_multi_url(mime)))) {
                paths = cs_plain_file_paths_from_clipboard_text_alloc(
                    text, strlen(text), 0);
            }
        }
        sqlite3_finalize(stmt);
    }
    return paths;
}

static void cs_clear_last_file_clip(void) {
    g_last_file_clip_id = -1;
    g_last_file_cleared_at = 0;
}

static void cs_note_clipboard_cleared(void) {
    if (!g_db) return;
    int64_t active_id = (int64_t)cs_db_get_active_clip_id(g_db);
    if (active_id >= 0 && cs_clip_is_file_item(active_id)) {
        g_last_file_clip_id = active_id;
        g_last_file_cleared_at = (int64_t)time(NULL);
    }
}

static int cs_text_matches_active_file_clip(const char *text, size_t len,
                                            int64_t *restore_id_out) {
    if (restore_id_out) *restore_id_out = -1;
    if (!text || len == 0 || !g_db)
        return 0;

    char *text_paths = cs_plain_file_paths_from_clipboard_text_alloc(text, len, 1);
    if (!text_paths)
        return 0;

    int64_t candidate_id = (int64_t)cs_db_get_active_clip_id(g_db);
    int from_handoff = 0;

    if (candidate_id < 0 && g_last_file_clip_id >= 0 && g_last_file_cleared_at > 0) {
        int64_t now = (int64_t)time(NULL);
        if (now >= g_last_file_cleared_at &&
            now - g_last_file_cleared_at <= CS_FILE_FALLBACK_HANDOFF_SEC) {
            candidate_id = g_last_file_clip_id;
            from_handoff = 1;
        } else {
            cs_clear_last_file_clip();
        }
    }

    int matched = 0;
    if (candidate_id >= 0) {
        char *clip_paths = cs_clip_get_file_paths_alloc(candidate_id);
        if (clip_paths && strcmp(text_paths, clip_paths) == 0) {
            matched = 1;
            if (from_handoff && restore_id_out)
                *restore_id_out = candidate_id;
        }
        free(clip_paths);
    }

    free(text_paths);
    return matched;
}

static int cs_should_ignore_file_text_fallback(const char *text, size_t len,
                                               int64_t *restore_id_out) {
    if (restore_id_out) *restore_id_out = -1;
    if (!text || len == 0) return 0;
    if (cs_file_payload_is_cut((const unsigned char *)text, len))
        return 0;

    if (cs_text_matches_opened_path_guard(text, len))
        return 1;

    return cs_text_matches_active_file_clip(text, len, restore_id_out);
}

static int cs_mkdir_p(const char *path) {
    char tmp[1024];
    char *p = NULL;
    size_t len;

    snprintf(tmp, sizeof(tmp), "%s", path);
    len = strlen(tmp);
    if (tmp[len - 1] == '/')
        tmp[len - 1] = 0;

    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(tmp, 0700) < 0 && errno != EEXIST) return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0700) < 0 && errno != EEXIST) return -1;
    return 0;
}

static int cs_db_open(void) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", g_db_path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (cs_mkdir_p(dir) < 0) {
            LOG("mkdir_p %s: %s", dir, strerror(errno));
            return 0;
        }
    }

    if (sqlite3_open(g_db_path, &g_db) != SQLITE_OK) {
        LOG("sqlite3_open: %s", sqlite3_errmsg(g_db));
        return 0;
    }

    sqlite3_exec(g_db, "PRAGMA journal_mode=WAL;",     NULL, NULL, NULL);
    sqlite3_exec(g_db, "PRAGMA synchronous=NORMAL;",   NULL, NULL, NULL);
    sqlite3_busy_timeout(g_db, 3000);
    sqlite3_exec(g_db, "PRAGMA temp_store=MEMORY;",    NULL, NULL, NULL);
    sqlite3_exec(g_db, "PRAGMA mmap_size=30000000;",   NULL, NULL, NULL);
    sqlite3_exec(g_db, "PRAGMA foreign_keys=ON;",      NULL, NULL, NULL);

    const char *ddl =
        "CREATE TABLE IF NOT EXISTS clips ("
        "  id        INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  type      INTEGER NOT NULL DEFAULT 0,"
        "  text      TEXT,"
        "  blob      BLOB,"
        "  mime_type TEXT,"
        "  preview   TEXT,"
        "  timestamp INTEGER NOT NULL,"
        "  starred   INTEGER NOT NULL DEFAULT 0"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_clips_timestamp ON clips(timestamp DESC);"
        "CREATE INDEX IF NOT EXISTS idx_clips_starred   ON clips(starred);";

    char *err = NULL;
    if (sqlite3_exec(g_db, ddl, NULL, NULL, &err) != SQLITE_OK) {
        LOG("DDL error: %s", err);
        sqlite3_free(err);
        return 0;
    }

    cs_db_ensure_app_state(g_db);
    cs_db_ensure_link_metadata(g_db);
    cs_db_ensure_activation_metadata(g_db);
    cs_db_set_active_clip_id(g_db, -1);

    LOG("database opened: %s", g_db_path);
    return 1;
}

static void cs_percent_decode(const char *src, char *out, size_t out_size) {
    char *dst = out;
    const char *end = out + out_size - 1;
    while (*src && dst < end) {
        if (*src == '%' &&
            isxdigit((unsigned char)src[1]) &&
            isxdigit((unsigned char)src[2])) {
            char hex[3] = { src[1], src[2], '\0' };
            *dst++ = (char)strtol(hex, NULL, 16);
            src += 3;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';

    if (dst > out && *(dst - 1) == '\r')
        *(dst - 1) = '\0';
}

static char *cs_make_preview(int type, const char *text,
                             const void *blob, size_t blob_len,
                             const char *mime_type) {
    (void)blob;
    char buf[256];

    switch (type) {
        case CS_TYPE_URL:
        case CS_TYPE_TEXT: {
            if (!text || !text[0]) return strdup("(empty)");

            int is_url = (type == CS_TYPE_URL) || (strncmp(text, "http://", 7) == 0 || strncmp(text, "https://", 8) == 0);
            
            if (is_url) {
                size_t text_len = strlen(text);
                if (text_len > 2000) text_len = 2000;
                
                char *url_buf = malloc(text_len + 1);
                if (!url_buf) return strdup("(empty)");
                
                size_t j = 0;
                for (size_t i = 0; text[i] && i < text_len; i++) {
                    unsigned char c = (unsigned char)text[i];
                    url_buf[j++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : (char)c;
                }
                url_buf[j] = '\0';
                return url_buf;
            }

            char tmp[128] = {0};
            size_t j = 0;
            for (size_t i = 0; text[i] && j < 120; i++) {
                unsigned char c = (unsigned char)text[i];
                tmp[j++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : (char)c;
            }
            int truncated = text[120] != '\0';
            snprintf(buf, sizeof(buf), "%s%s", tmp, truncated ? "…" : "");
            return strdup(buf);
        }	  

        case CS_TYPE_IMAGE: {
	    const char *label = "Image";

	    if (cs_image_mime_is_known(mime_type)) {
	        label = "Copied image";
	    }

	    char size_str[64];
	    if (blob_len < 1024)
	        snprintf(size_str, sizeof(size_str), "%zu B", blob_len);
	    else if (blob_len < 1024 * 1024)
	        snprintf(size_str, sizeof(size_str), "%.1f KB", blob_len / 1024.0);
	    else
	        snprintf(size_str, sizeof(size_str), "%.1f MB",
			 blob_len / (1024.0 * 1024.0));

	    time_t now_t = time(NULL);
	    struct tm tm_now;
	    char dt_str[32] = {0};
	    if (localtime_r(&now_t, &tm_now) &&
	        strftime(dt_str, sizeof(dt_str), "%Y-%m-%d %H:%M:%S", &tm_now) > 0) {
	        snprintf(buf, sizeof(buf), "%s — %s — %s", label, size_str, dt_str);
	    } else {
	        snprintf(buf, sizeof(buf), "%s — %s", label, size_str);
	    }
	    return strdup(buf);
	}
	  
        case CS_TYPE_FILE:
        case CS_TYPE_FOLDER:
        case CS_TYPE_MULTI: {
	    if (!text) return strdup("(empty)");

            if (type == CS_TYPE_MULTI && cs_mime_is_multi_url(mime_type)) {
                int count = 0;
                const char *first = text;
                const char *p = text;

                while (p && *p) {
                    const char *nl = strchr(p, '\n');
                    size_t len = nl ? (size_t)(nl - p) : strlen(p);
                    if (len > 0) count++;
                    p = nl ? nl + 1 : NULL;
                }

                const char *nl = strchr(first, '\n');
                size_t first_len = nl ? (size_t)(nl - first) : strlen(first);

                if (count > 1)
                    snprintf(buf, sizeof(buf), "%.*s (+%d)",
                             (int)(first_len > 180 ? 180 : first_len),
                             first, count - 1);
                else
                    snprintf(buf, sizeof(buf), "%.*s",
                             (int)(first_len > 220 ? 220 : first_len), first);

                return strdup(buf);
            }

            const char *scan = text;
            if (strncmp(scan, "copy\n", 5) == 0 || strncmp(scan, "cut\n", 4) == 0) {
                scan = strchr(scan, '\n');
                if (scan) scan++;
                else      scan = text;
            }
	    if (!scan || !*scan) return strdup("(empty)");

            int count = 0;
            const char *p = scan;
            while (p && *p) {
                const char *nl = strchr(p, '\n');
                size_t ll = nl ? (size_t)(nl - p) : strlen(p);
                if (ll > 0) count++;
                p = nl ? nl + 1 : NULL;
            }

            const char *nl1 = strchr(scan, '\n');
            size_t first_len = nl1 ? (size_t)(nl1 - scan) : strlen(scan);
            char first[512];
            snprintf(first, sizeof(first), "%.*s", (int)first_len, scan);

            char decoded_first[512];
            const char *uri_src = (strncmp(first, "file://", 7) == 0) ? first + 7 : first;
            cs_percent_decode(uri_src, decoded_first, sizeof(decoded_first));
            const char *bptr = strrchr(decoded_first, '/');
            const char *base = (bptr && *(bptr + 1)) ? bptr + 1 : decoded_first;

            char basename[64];
            strncpy(basename, base, sizeof(basename) - 1);
            basename[sizeof(basename) - 1] = '\0';

            if (count > 1)
	        snprintf(buf, sizeof(buf), "%s (+%d)", basename, count - 1);
            else
	        snprintf(buf, sizeof(buf), "%s", basename);
            return strdup(buf);
        }
    }
    return strdup("(unknown)");
}

static int cs_is_only_whitespace(const char *text) {
    if (!text) return 1;
    for (const char *p = text; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\v' && c != '\f') {
            return 0;
        }
    }
    return 1;
}

static char *cs_trim_ascii_in_place(char *s) {
    if (!s) return NULL;

    while (*s && isspace((unsigned char)*s))
        s++;

    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)*(end - 1)))
        *--end = '\0';

    return s;
}

static int cs_uri_list_contains_file_uri(const char *text) {
    if (!text || !text[0])
        return 0;

    char *copy = strdup(text);
    if (!copy)
        return 0;

    int found = 0;
    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);
    while (line) {
        char *trimmed = cs_trim_ascii_in_place(line);

        if (trimmed && trimmed[0] && trimmed[0] != '#' &&
            strncmp(trimmed, "file://", 7) == 0) {
            found = 1;
            break;
        }

        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);
    return found;
}

static int64_t cs_db_insert(int type,
                            const char *text,
                            const void *blob, size_t blob_len,
                            const char *mime_type) {
    char *normalized_url = NULL;

    int requested_multi_url =
        (type == CS_TYPE_MULTI && cs_mime_is_multi_url(mime_type));

    if (type == CS_TYPE_TEXT || type == CS_TYPE_URL || requested_multi_url) {
        normalized_url = cs_normalize_url_list_alloc(text, 0);
        if (normalized_url) {
            text = normalized_url;

            /*
             * Any textual payload made exclusively of URLs is classified in
             * one place. Tokens may be separated by spaces, tabs or line
             * breaks; storage is normalized to one URL per line.
             */
            if (cs_count_url_items(normalized_url) > 1) {
                type = CS_TYPE_MULTI;
                mime_type = CS_MIME_MULTI_URL;
            } else {
                type = CS_TYPE_URL;
                mime_type = "text/plain;charset=utf-8";
            }
        } else if (type == CS_TYPE_URL || requested_multi_url) {
            type = CS_TYPE_TEXT;
            mime_type = "text/plain;charset=utf-8";
        }
    }

    if ((type == CS_TYPE_TEXT || type == CS_TYPE_URL ||
         (type == CS_TYPE_MULTI && cs_mime_is_multi_url(mime_type))) &&
        cs_is_only_whitespace(text)) {
        cs_db_set_active_clip_id(g_db, -1);
        free(normalized_url);
        return -1;
    }

    int generated = 0;
    int64_t expires_at = 0;
    if ((type == CS_TYPE_URL ||
         (type == CS_TYPE_MULTI && cs_mime_is_multi_url(mime_type))) &&
        text && text[0]) {
        generated = cs_take_generated_link_guard(text, &expires_at);
    }

    int64_t now = (int64_t)time(NULL);
    sqlite3_stmt *stmt = NULL;
    int updated = 0;
    int64_t updated_id = -1;

    if (type == CS_TYPE_IMAGE && blob && blob_len > 0) {
        const char *sql_upd = "UPDATE clips SET timestamp = ? WHERE type = ? AND length(blob) = ? AND blob = ?;";
        if (sqlite3_prepare_v2(g_db, sql_upd, -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, now);
            sqlite3_bind_int(stmt, 2, type);
            sqlite3_bind_int(stmt, 3, (int)blob_len);
            sqlite3_bind_blob(stmt, 4, blob, (int)blob_len, SQLITE_STATIC);
            sqlite3_step(stmt);
            if (sqlite3_changes(g_db) > 0) updated = 1;
            sqlite3_finalize(stmt);

            if (updated && sqlite3_prepare_v2(g_db,
                "SELECT id FROM clips WHERE type = ? AND length(blob) = ? AND blob = ? "
                "ORDER BY timestamp DESC, id DESC LIMIT 1;",
                -1, &stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int(stmt, 1, type);
                sqlite3_bind_int(stmt, 2, (int)blob_len);
                sqlite3_bind_blob(stmt, 3, blob, (int)blob_len, SQLITE_STATIC);
                if (sqlite3_step(stmt) == SQLITE_ROW)
                    updated_id = sqlite3_column_int64(stmt, 0);
                sqlite3_finalize(stmt);
            }
        }
    } else if (text && text[0] != '\0') {
        const char *sql_upd =
            "UPDATE clips SET timestamp = ?, "
            "generated = CASE WHEN ? THEN 1 ELSE generated END, "
            "expires_at = CASE WHEN ? THEN ? ELSE expires_at END "
            "WHERE type = ? AND text = ?;";
        if (sqlite3_prepare_v2(g_db, sql_upd, -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, now);
            sqlite3_bind_int(stmt, 2, generated);
            sqlite3_bind_int(stmt, 3, generated);
            sqlite3_bind_int64(stmt, 4, expires_at);
            sqlite3_bind_int(stmt, 5, type);
            sqlite3_bind_text(stmt, 6, text, -1, SQLITE_STATIC);
            sqlite3_step(stmt);
            if (sqlite3_changes(g_db) > 0) updated = 1;
            sqlite3_finalize(stmt);

            if (updated && sqlite3_prepare_v2(g_db,
                "SELECT id FROM clips WHERE type = ? AND text = ? "
                "ORDER BY timestamp DESC, id DESC LIMIT 1;",
                -1, &stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int(stmt, 1, type);
                sqlite3_bind_text(stmt, 2, text, -1, SQLITE_STATIC);
                if (sqlite3_step(stmt) == SQLITE_ROW)
                    updated_id = sqlite3_column_int64(stmt, 0);
                sqlite3_finalize(stmt);
            }
        }
    }

    if (updated) {
        cs_db_set_active_clip_id(g_db, updated_id);
        LOG("identical duplicate found, moved to top");
        free(normalized_url);
        return updated_id;
    }

    char *preview = cs_make_preview(type, text, blob, blob_len, mime_type);

    const char *sql_ins =
        "INSERT INTO clips(type,text,blob,mime_type,preview,timestamp,starred,"
        "generated,expires_at) VALUES(?,?,?,?,?,?,0,?,?);";

    if (sqlite3_prepare_v2(g_db, sql_ins, -1, &stmt, NULL) != SQLITE_OK) {
        LOG("prepare insert: %s", sqlite3_errmsg(g_db));
        free(preview);
        free(normalized_url);
        return -1;
    }

    sqlite3_bind_int(stmt, 1, type);

    if (text) sqlite3_bind_text(stmt, 2, text, -1, SQLITE_STATIC);
    else      sqlite3_bind_null(stmt, 2);

    if (blob && blob_len > 0) sqlite3_bind_blob(stmt, 3, blob, (int)blob_len, SQLITE_STATIC);
    else                      sqlite3_bind_null(stmt, 3);

    if (mime_type) sqlite3_bind_text(stmt, 4, mime_type, -1, SQLITE_STATIC);
    else           sqlite3_bind_null(stmt, 4);

    sqlite3_bind_text(stmt, 5, preview, -1, SQLITE_STATIC);
    sqlite3_bind_int64(stmt, 6, now);
    sqlite3_bind_int(stmt, 7, generated);
    sqlite3_bind_int64(stmt, 8, expires_at);

    int64_t inserted_id = -1;
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        LOG("insert error: %s", sqlite3_errmsg(g_db));
    } else {
        inserted_id = sqlite3_last_insert_rowid(g_db);
        cs_db_set_active_clip_id(g_db, inserted_id);
        LOG("saved: %s", preview);
    }

    sqlite3_finalize(stmt);
    free(preview);
    free(normalized_url);
    return inserted_id;
}

static void cs_db_prune(void) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db,
            "DELETE FROM clips WHERE starred=0 AND id NOT IN ("
            "  SELECT id FROM clips WHERE starred=0"
            "  ORDER BY timestamp DESC LIMIT ?"
            ");",
            -1, &stmt, NULL) != SQLITE_OK) {
        LOG("cs_db_prune prepare: %s", sqlite3_errmsg(g_db));
        return;
    }
    sqlite3_bind_int(stmt, 1, CS_MAX_HISTORY);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

static void cs_cleanup_expired_if_due(void) {
    int64_t now = (int64_t)time(NULL);
    if (now < g_next_expiry_cleanup) return;

    int deleted = cs_db_delete_expired_clips(g_db, now);
    if (deleted > 0)
        LOG("removed %d expired generated link%s",
            deleted, deleted == 1 ? "" : "s");

    g_next_expiry_cleanup = now + CS_EXPIRY_CLEANUP_INTERVAL_SEC;
}

static void cs_intern_atoms(void) {
    CS_ATOM_CLIPBOARD       = XInternAtom(g_dpy, "CLIPBOARD",         False);
    CS_ATOM_TARGETS         = XInternAtom(g_dpy, "TARGETS",           False);
    CS_ATOM_INCR            = XInternAtom(g_dpy, "INCR",              False);
    CS_ATOM_UTF8_STRING     = XInternAtom(g_dpy, "UTF8_STRING",       False);
    CS_ATOM_TEXT            = XInternAtom(g_dpy, "TEXT",              False);
    CS_ATOM_TEXT_PLAIN      = XInternAtom(g_dpy, "text/plain",        False);
    CS_ATOM_TEXT_PLAIN_UTF8 = XInternAtom(g_dpy, "text/plain;charset=utf-8", False);
    CS_ATOM_URI_LIST        = XInternAtom(g_dpy, "text/uri-list",     False);
    CS_ATOM_GNOME_FILES     = XInternAtom(g_dpy, "x-special/gnome-copied-files", False);
    CS_ATOM_PNG             = XInternAtom(g_dpy, "image/png",         False);
    CS_ATOM_JPEG            = XInternAtom(g_dpy, "image/jpeg",        False);
    CS_ATOM_BMP             = XInternAtom(g_dpy, "image/bmp",         False);
    CS_ATOM_TIFF            = XInternAtom(g_dpy, "image/tiff",        False);
    CS_ATOM_WEBP            = XInternAtom(g_dpy, "image/webp",        False);
    CS_ATOM_GIF             = XInternAtom(g_dpy, "image/gif",         False);
    CS_ATOM_SVG             = XInternAtom(g_dpy, "image/svg+xml",     False);
    CS_ATOM_HEIF            = XInternAtom(g_dpy, "image/heif",        False);
    CS_ATOM_AVIF            = XInternAtom(g_dpy, "image/avif",        False);
    CS_ATOM_HEIC            = XInternAtom(g_dpy, "image/heic",        False);
    CS_ATOM_JXL             = XInternAtom(g_dpy, "image/jxl",         False);
    CS_ATOM_ICO             = XInternAtom(g_dpy, "image/vnd.microsoft.icon", False);
    CS_ATOM_XPM             = XInternAtom(g_dpy, "image/x-xpixmap",   False);
    CS_ATOM_PBM             = XInternAtom(g_dpy, "image/x-portable-bitmap",   False);
    CS_ATOM_PROPERTY        = XInternAtom(g_dpy, "clipstar_prop",     False);
}

static size_t cs_x_property_item_size(int actual_format) {
    switch (actual_format) {
        case 8:  return sizeof(char);
        case 16: return sizeof(short);
        case 32: return sizeof(long);
        default: return 0;
    }
}

static int cs_file_payload_is_cut(const unsigned char *data, size_t len) {
    if (!data || len == 0) return 0;

    /*
     * Nautilus/GNOME uses x-special/gnome-copied-files for file clipboard
     * operations. For copied files/folders the payload starts with:
     *
     *   copy\nfile:///...
     *
     * For cut files/folders the payload starts with:
     *
     *   cut\nfile:///...
     *
     * Cut entries should not be persisted because, after paste/move, the
     * original path can become a ghost path in the history database.
     */
    if (len >= 4 && memcmp(data, "cut\n", 4) == 0)
        return 1;

    if (len >= 5 && memcmp(data, "cut\r\n", 5) == 0)
        return 1;

    return 0;
}

static unsigned char *cs_request_target(Atom target, size_t *out_len) {
    *out_len = 0;

    XDeleteProperty(g_dpy, g_win, CS_ATOM_PROPERTY);
    XFlush(g_dpy);

    XConvertSelection(g_dpy, CS_ATOM_CLIPBOARD, target, CS_ATOM_PROPERTY,
                      g_win, CurrentTime);
    XFlush(g_dpy);

    XEvent ev;
    int waited = 0;
    while (waited < 2000) {
        if (XCheckTypedWindowEvent(g_dpy, g_win, SelectionNotify, &ev))
            break;
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000000L };
        nanosleep(&ts, NULL);
        waited += 10;
    }
    if (waited >= 2000) return NULL;

    XSelectionEvent *se = &ev.xselection;
    if (se->property == None) return NULL;

    Atom actual_type;
    int  actual_format;
    unsigned long nitems, bytes_after;
    unsigned char *prop = NULL;

    XGetWindowProperty(g_dpy, g_win, CS_ATOM_PROPERTY,
                       0, 0, False, AnyPropertyType,
                       &actual_type, &actual_format,
                       &nitems, &bytes_after, &prop);
    if (prop) { XFree(prop); prop = NULL; }

    if (actual_type == CS_ATOM_INCR) {
        XDeleteProperty(g_dpy, g_win, CS_ATOM_PROPERTY);
        XFlush(g_dpy);

        unsigned char *buf = NULL;
        size_t total = 0;

        while (1) {
            int found = 0;
            int w2 = 0;
            while (w2 < CS_MAX_HISTORY) {
                if (XCheckTypedWindowEvent(g_dpy, g_win, PropertyNotify, &ev)) {
                    if (ev.xproperty.atom == CS_ATOM_PROPERTY &&
                        ev.xproperty.state == PropertyNewValue) {
                        found = 1;
                        break;
                    }
                }
                struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000000L };
                nanosleep(&ts, NULL);
                w2 += 10;
            }
            if (!found) break;

            XGetWindowProperty(g_dpy, g_win, CS_ATOM_PROPERTY,
                               0, 0x7FFFFFFF, True, AnyPropertyType,
                               &actual_type, &actual_format,
                               &nitems, &bytes_after, &prop);

            if (!nitems || !prop) {
                if (prop) XFree(prop);
                break;
            }

            size_t item_size = cs_x_property_item_size(actual_format);
            if (item_size == 0) {
                XFree(prop);
                free(buf);
                return NULL;
            }

            size_t chunk_bytes = (size_t)nitems * item_size;

            if (total + chunk_bytes > CS_MAX_IMG_LEN) {
                XFree(prop);
                free(buf);
                return NULL;
            }

            unsigned char *new_buf = realloc(buf, total + chunk_bytes);
            if (!new_buf) {
                free(buf);
                XFree(prop);
                return NULL;
            }
            buf = new_buf;
            memcpy(buf + total, prop, chunk_bytes);
            total += chunk_bytes;
            XFree(prop);
        }

        *out_len = total;
        return buf;
    }

    XGetWindowProperty(g_dpy, g_win, CS_ATOM_PROPERTY,
                       0, 0x7FFFFFFF, True, AnyPropertyType,
                       &actual_type, &actual_format,
                       &nitems, &bytes_after, &prop);

    if (!prop || !nitems) {
        if (prop) XFree(prop);
        return NULL;
    }

    size_t item_size = cs_x_property_item_size(actual_format);
    if (item_size == 0) {
        XFree(prop);
        return NULL;
    }

    size_t nbytes = (size_t)nitems * item_size;
    unsigned char *out = malloc(nbytes + 1);
    memcpy(out, prop, nbytes);
    out[nbytes] = '\0';
    XFree(prop);

    *out_len = nbytes;
    return out;
}

static Atom *cs_get_targets(int *n_targets) {
    *n_targets = 0;

    size_t len = 0;
    unsigned char *data = cs_request_target(CS_ATOM_TARGETS, &len);
    if (!data || len == 0) {
        free(data);
        return NULL;
    }

    int n = (int)(len / sizeof(Atom));
    Atom *targets = malloc(len);
    
    if (!targets) {
		free(data);
		return NULL;
    }
    
    memcpy(targets, data, len);
    free(data);
    *n_targets = n;
    return targets;
}

static int cs_targets_contain(Atom *targets, int n, Atom a) {
    for (int i = 0; i < n; i++)
        if (targets[i] == a) return 1;
    return 0;
}

static void cs_process_clipboard(void) {
    Window owner = XGetSelectionOwner(g_dpy, CS_ATOM_CLIPBOARD);
    if (owner == None) {
        cs_note_clipboard_cleared();
        cs_db_set_active_clip_id(g_db, -1);
        return;
    }
    if (owner == g_win) return;

    int accepted_clip = 0;

    int n_targets = 0;
    Atom *targets = cs_get_targets(&n_targets);
    if (!targets) {
        cs_note_clipboard_cleared();
        cs_db_set_active_clip_id(g_db, -1);
        return;
    }


    Atom file_target = None;
    if (cs_targets_contain(targets, n_targets, CS_ATOM_GNOME_FILES))
        file_target = CS_ATOM_GNOME_FILES;
    else if (cs_targets_contain(targets, n_targets, CS_ATOM_URI_LIST))
        file_target = CS_ATOM_URI_LIST;

    if (file_target != None) {
        size_t len = 0;
        unsigned char *data = cs_request_target(file_target, &len);
        if ((!data || len == 0) &&
            file_target == CS_ATOM_GNOME_FILES &&
            cs_targets_contain(targets, n_targets, CS_ATOM_URI_LIST)) {
            free(data);
            file_target = CS_ATOM_URI_LIST;
            data = cs_request_target(file_target, &len);
        }
        if (data && len > 0) {
            if (file_target == CS_ATOM_GNOME_FILES &&
                cs_file_payload_is_cut(data, len)) {
                LOG("cut file/folder detected, skipping insertion");
                cs_clear_last_file_clip();
                cs_db_set_active_clip_id(g_db, -1);
                free(data);
                free(targets);
                return;
            }

            const char *mime = (file_target == CS_ATOM_GNOME_FILES)
                               ? "x-special/gnome-copied-files"
                               : "text/uri-list";

            int is_file_payload = (file_target == CS_ATOM_GNOME_FILES) ||
                                  cs_uri_list_contains_file_uri((char *)data);

            if (is_file_payload) {
                int64_t restore_id = -1;
                if (file_target == CS_ATOM_URI_LIST &&
                    cs_text_matches_active_file_clip((char *)data, len, &restore_id)) {
                    if (restore_id >= 0) {
                        cs_db_set_active_clip_id(g_db, restore_id);
                        g_last_file_clip_id = restore_id;
                        g_last_file_cleared_at = 0;
                    }
                    LOG("text/uri-list fallback matches active file item, preserving it");
                    free(data);
                    free(targets);
                    return;
                }

                int has_dir = 0, has_file = 0;
                char *payload = strndup((char *)data, len);
                if (payload) {
                    char *line = payload;
                    while (line && *line) {
                        char *nl = strchr(line, '\n');
                        if (nl) *nl = '\0';
                        line = cs_trim_ascii_in_place(line);

                        if (line && strncmp(line, "file://", 7) == 0) {
                            const char *uri_path = (strncmp(line, "file://localhost/", 17) == 0)
                                                   ? line + strlen("file://localhost")
                                                   : line + 7;
                            char decoded[4096];
                            cs_percent_decode(uri_path, decoded, sizeof(decoded));
                            struct stat st;
                            if (stat(decoded, &st) == 0) {
                                if (S_ISDIR(st.st_mode)) has_dir = 1;
                                else has_file = 1;
                            } else { has_file = 1; }
                        }
                        line = nl ? nl + 1 : NULL;
                    }
                    free(payload);
                }

                int path_count = 0;
                char *payload_count = strndup((char *)data, len);
                if (payload_count) {
                    char *line = payload_count;
                    while (line && *line) {
                        char *nl = strchr(line, '\n');
                        if (nl) *nl = '\0';
                        line = cs_trim_ascii_in_place(line);

                        if (line && strncmp(line, "file://", 7) == 0) {
                            path_count++;
                        }

                        line = nl ? nl + 1 : NULL;
                    }
                    free(payload_count);
                }

                int item_type;
                if (path_count > 1) {
                    item_type = CS_TYPE_MULTI;
                } else {
                    item_type = (has_dir && !has_file) ? CS_TYPE_FOLDER : CS_TYPE_FILE;
                }

                int64_t saved_id = cs_db_insert(item_type, (char *)data, NULL, 0, mime);
                if (saved_id >= 0) {
                    accepted_clip = 1;
                    g_last_file_clip_id = saved_id;
                    g_last_file_cleared_at = 0;
                }
            } else {
                int64_t edited_id = -1;
                int64_t restore_id = -1;
                if (cs_take_edited_text_guard((char *)data, len, &edited_id)) {
                    cs_clear_last_file_clip();
                    cs_db_set_active_clip_id(g_db, edited_id);
                    accepted_clip = 1;
                    LOG("edited textual item synchronized without creating a duplicate");
                } else if (cs_should_ignore_file_text_fallback((char *)data, len, &restore_id)) {
                    if (restore_id >= 0) {
                        cs_db_set_active_clip_id(g_db, restore_id);
                        g_last_file_clip_id = restore_id;
                        g_last_file_cleared_at = 0;
                    }
                    LOG("file/folder text fallback detected, preserving active file item");
                    free(data);
                    free(targets);
                    return;
                } else {
                    char *urls = cs_normalize_url_list_alloc((char *)data, 1);
                    if (urls) {
                        int type = cs_take_multi_url_guard(urls)
                            ? CS_TYPE_MULTI : CS_TYPE_URL;
                        const char *url_mime = (type == CS_TYPE_MULTI)
                            ? CS_MIME_MULTI_URL : "text/plain;charset=utf-8";

                        if (cs_db_insert(type, urls, NULL, 0, url_mime) >= 0) {
                            accepted_clip = 1;
                            cs_clear_last_file_clip();
                        }
                        free(urls);
                    } else {
                        if (cs_db_insert(CS_TYPE_TEXT, (char *)data, NULL, 0, "text/plain;charset=utf-8") >= 0) {
                            accepted_clip = 1;
                            cs_clear_last_file_clip();
                        }
                    }
                }
            }

            cs_db_prune();
            free(data);
        }
    } else {

	static const struct {
	    Atom        *atom;
  	    const char  *mime;
	} cs_img_formats[] = {
	    { &CS_ATOM_PNG,  "image/png"                   },
	    { &CS_ATOM_JPEG, "image/jpeg"                  },
	    { &CS_ATOM_WEBP, "image/webp"                  },
	    { &CS_ATOM_GIF,  "image/gif"                   },
	    { &CS_ATOM_SVG,  "image/svg+xml"               },
	    { &CS_ATOM_TIFF, "image/tiff"                  },
	    { &CS_ATOM_BMP,  "image/bmp"                   },
	    { &CS_ATOM_HEIF, "image/heif"                  },
	    { &CS_ATOM_AVIF, "image/avif"                  },
	    { &CS_ATOM_HEIC, "image/heic"                  },
	    { &CS_ATOM_JXL,  "image/jxl"                   },
	    { &CS_ATOM_ICO,  "image/vnd.microsoft.icon"    },
	    { &CS_ATOM_XPM,  "image/x-xpixmap"             },
	    { &CS_ATOM_PBM,  "image/x-portable-bitmap"     },
	};

#define CS_IMG_FORMATS_N (sizeof(cs_img_formats) / sizeof(cs_img_formats[0]))

	Atom        img_target = None;
	const char *img_mime   = NULL;

	for (size_t i = 0; i < CS_IMG_FORMATS_N; i++) {
	    if (cs_targets_contain(targets, n_targets, *cs_img_formats[i].atom)) {
	        img_target = *cs_img_formats[i].atom;
		img_mime   =  cs_img_formats[i].mime;
		break;
	    }
	}
	        
        if (img_target != None) {
            size_t len = 0;
            unsigned char *data = cs_request_target(img_target, &len);
            if (data && len > 0) {
                if (cs_db_insert(CS_TYPE_IMAGE, NULL, data, len, img_mime) >= 0) {
                    accepted_clip = 1;
                    cs_clear_last_file_clip();
                }
                cs_db_prune();
                free(data);
            }
        } else {
            Atom text_target = CS_ATOM_UTF8_STRING;
            if (!cs_targets_contain(targets, n_targets, CS_ATOM_UTF8_STRING)) {
                if (cs_targets_contain(targets, n_targets, CS_ATOM_TEXT_PLAIN_UTF8))
                    text_target = CS_ATOM_TEXT_PLAIN_UTF8;
                else if (cs_targets_contain(targets, n_targets, CS_ATOM_TEXT_PLAIN))
                    text_target = CS_ATOM_TEXT_PLAIN;
            }
            size_t len = 0;
            unsigned char *data = cs_request_target(text_target, &len);
            if (data && len > 0) {
                int64_t edited_id = -1;
                int64_t restore_id = -1;
                if (cs_take_edited_text_guard((char *)data, len, &edited_id)) {
                    cs_clear_last_file_clip();
                    cs_db_set_active_clip_id(g_db, edited_id);
                    accepted_clip = 1;
                    LOG("edited textual item synchronized without creating a duplicate");
                } else if (cs_file_payload_is_cut(data, len)) {
                    LOG("cut file/folder text fallback detected, skipping insertion");
                    cs_clear_last_file_clip();
                    cs_db_set_active_clip_id(g_db, -1);
                    free(data);
                    free(targets);
                    return;
                } else if (cs_should_ignore_file_text_fallback((char *)data, len, &restore_id)) {
                    if (restore_id >= 0) {
                        cs_db_set_active_clip_id(g_db, restore_id);
                        g_last_file_clip_id = restore_id;
                        g_last_file_cleared_at = 0;
                    }
                    LOG("file/folder text fallback detected, preserving active file item");
                    free(data);
                    free(targets);
                    return;
                } else {
                    char *urls = cs_normalize_url_list_alloc((char *)data, 0);
                    if (urls) {
                        int type = cs_take_multi_url_guard(urls)
                            ? CS_TYPE_MULTI : CS_TYPE_URL;
                        const char *url_mime = (type == CS_TYPE_MULTI)
                            ? CS_MIME_MULTI_URL : "text/plain;charset=utf-8";

                        if (cs_db_insert(type, urls, NULL, 0, url_mime) >= 0) {
                            accepted_clip = 1;
                            cs_clear_last_file_clip();
                        }
                        free(urls);
                    } else {
                        if (cs_db_insert(CS_TYPE_TEXT, (char *)data, NULL, 0, "text/plain;charset=utf-8") >= 0) {
                            accepted_clip = 1;
                            cs_clear_last_file_clip();
                        }
                    }
                }
                cs_db_prune();
                free(data);
            }
        }
    }
    if (!accepted_clip) {
        cs_note_clipboard_cleared();
        cs_db_set_active_clip_id(g_db, -1);
    }

    free(targets);
}

static void cs_event_loop(void) {
    Window prev_owner = None;
    int    prev_timestamp = 0;

    LOG("watching CLIPBOARD on display %s", XDisplayName(NULL));

    while (g_running) {
        cs_cleanup_expired_if_due();
        XEvent ev;
        while (XPending(g_dpy)) {
            XNextEvent(g_dpy, &ev);
        }

        Window owner = XGetSelectionOwner(g_dpy, CS_ATOM_CLIPBOARD);
        if (owner != None && owner != g_win && owner != prev_owner) {
            prev_owner    = owner;
            prev_timestamp = 1;
            cs_process_clipboard();
        } else if (owner != None && owner != g_win && prev_timestamp) {
        }

        struct timespec ts = {
            .tv_sec  = CS_POLL_MS / 1000,
            .tv_nsec = (CS_POLL_MS % 1000) * 1000000L,
        };
        nanosleep(&ts, NULL);
    }
}

#ifdef HAVE_XFIXES
#include <X11/extensions/Xfixes.h>

static void cs_event_loop_xfixes(void) {
    int event_base, error_base;
    if (!XFixesQueryExtension(g_dpy, &event_base, &error_base)) {
        LOG("XFixes not available, falling back to polling");
        cs_event_loop();
        return;
    }

    XFixesSelectSelectionInput(g_dpy, g_win, CS_ATOM_CLIPBOARD,
                               XFixesSetSelectionOwnerNotifyMask |
                               XFixesSelectionClientCloseNotifyMask);

    LOG("watching CLIPBOARD via XFixes on display %s", XDisplayName(NULL));

    while (g_running) {
        cs_cleanup_expired_if_due();
        XEvent ev;
        if (XPending(g_dpy)) {
            XNextEvent(g_dpy, &ev);
            if (ev.type == event_base + XFixesSelectionNotify) {
                XFixesSelectionNotifyEvent *sne = (XFixesSelectionNotifyEvent *)&ev;
                if (sne->selection == CS_ATOM_CLIPBOARD &&
                    sne->subtype == XFixesSetSelectionOwnerNotify &&
                    sne->owner != g_win) {
                    cs_process_clipboard();
                }
            }
        } else {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 20 * 1000000L };
            nanosleep(&ts, NULL);
        }
    }
}
#endif /* HAVE_XFIXES */

int run_daemon(void) {
    resolve_lock_dir();
    char daemon_lock[320];
    snprintf(daemon_lock, sizeof(daemon_lock), "%s/clipstar-daemon.lock", g_lock_dir);

    int lock_fd = acquire_instance_lock(daemon_lock);
    if (lock_fd < 0) {
        fprintf(stderr, "clipstar-daemon: already running (lock: %s)\n", daemon_lock);
        return 1;
    }

    resolve_db_path();

    signal(SIGINT,  cs_sig_handler);
    signal(SIGTERM, cs_sig_handler);
    signal(SIGHUP,  cs_sig_handler);
    signal(SIGPIPE, SIG_IGN);

    g_dpy = XOpenDisplay(NULL);
    if (!g_dpy) {
        LOG("cannot open display (DISPLAY=%s)",
			getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
		close(lock_fd);
		unlink(daemon_lock);
		return 1;
    }

    int screen = DefaultScreen(g_dpy);
    g_win = XCreateSimpleWindow(g_dpy, RootWindow(g_dpy, screen),
                                0, 0, 1, 1, 0,
                                BlackPixel(g_dpy, screen),
                                BlackPixel(g_dpy, screen));

    XSelectInput(g_dpy, g_win, PropertyChangeMask);
    XFlush(g_dpy);

    cs_intern_atoms();

    if (!cs_db_open()) {
        XDestroyWindow(g_dpy, g_win);
        XCloseDisplay(g_dpy);
        close(lock_fd);
		unlink(daemon_lock);
        return 1;
    }

    int curl_ready = (curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    if (!curl_ready) {
        LOG("libcurl global initialization failed; sharing is unavailable");
    } else if (!cs_share_service_start()) {
        LOG("sharing service could not be started");
    }

    LOG("started (pid %d)", (int)getpid());

#ifdef HAVE_XFIXES
    cs_event_loop_xfixes();
#else
    cs_event_loop();
#endif

    LOG("shutting down");

    if (curl_ready) {
        cs_share_service_stop();
        curl_global_cleanup();
    }

    sqlite3_close(g_db);
    XDestroyWindow(g_dpy, g_win);
    XCloseDisplay(g_dpy);
    unlink(daemon_lock);
    close(lock_fd);
    return 0;
}
