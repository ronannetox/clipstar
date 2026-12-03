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
 * clipstar-ipc.c
 *
 * UI-agnostic Unix-socket IPC client and SQLite app_state event tracker.
 */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "clipstar-ipc.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

static void set_ipc_msg(char *out, size_t sz, const char *msg) {
    if (out && sz > 0)
        snprintf(out, sz, "%s", msg ? msg : "");
}

static int64_t app_state_get_int64(sqlite3 *db, const char *key, int64_t fallback) {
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

static char *app_state_get_text_alloc(sqlite3 *db, const char *key) {
    if (!db || !key) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *value = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT value FROM app_state WHERE key = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *text = (const char *)sqlite3_column_text(stmt, 0);
            if (text) value = strdup(text);
        }
        sqlite3_finalize(stmt);
    }
    return value;
}

static void app_state_set_int64(sqlite3 *db, const char *key, int64_t value) {
    if (!db || !key) return;

    char text[32];
    snprintf(text, sizeof(text), "%" PRId64, value);

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "INSERT INTO app_state(key, value) VALUES(?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, text, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
}

void cs_ipc_tracker_init(CsShareTracker *tracker, CsCore *core) {
    if (!tracker) return;
    tracker->seen_event = 0;
    if (!core || !core->db) return;

    int64_t event_id    = app_state_get_int64(core->db, "share_event_id", 0);
    int64_t ack_id      = app_state_get_int64(core->db, "share_event_ack", 0);
    int64_t notified_id = app_state_get_int64(core->db, "share_event_notified", 0);

    if (event_id > ack_id && event_id > notified_id)
        tracker->seen_event = ack_id;
    else
        tracker->seen_event = event_id;

    if (event_id > 0 && event_id <= notified_id && ack_id < event_id)
        app_state_set_int64(core->db, "share_event_ack", event_id);
}

int cs_ipc_tracker_poll(CsShareTracker *tracker, CsCore *core,
                        char *msg_out, size_t msg_sz,
                        int *success_out, int64_t *clip_id_out) {
    set_ipc_msg(msg_out, msg_sz, "");
    if (success_out) *success_out = 0;
    if (clip_id_out) *clip_id_out = -1;
    if (!tracker || !core || !core->db) return 0;

    int64_t event_id = app_state_get_int64(core->db, "share_event_id", 0);
    if (event_id <= tracker->seen_event) return 0;

    int success         = app_state_get_int64(core->db, "share_success", 0) != 0;
    int64_t clip_id     = app_state_get_int64(core->db, "share_result_clip_id", -1);
    int64_t notified_id = app_state_get_int64(core->db, "share_event_notified", 0);

    if (event_id > notified_id) {
        char *message = app_state_get_text_alloc(core->db, "share_message");
        if (message && message[0])
            set_ipc_msg(msg_out, msg_sz, message);
        free(message);
    }

    if (success_out) *success_out = success;
    if (clip_id_out) *clip_id_out = clip_id;

    tracker->seen_event = event_id;
    app_state_set_int64(core->db, "share_event_ack", event_id);
    return 1;
}

static int write_full_fd(int fd, const void *buf, size_t len) {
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

static int read_full_fd(int fd, void *buf, size_t len) {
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

static int open_share_socket(void) {
    char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    cs_share_socket_path(socket_path, sizeof(socket_path));
    if (!socket_path[0]) return -1;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int cs_ipc_send_inline_url_request(CsShareOperation operation,
                                   const char *url,
                                   CsShareReply *reply) {
    if (!reply) return 0;
    memset(reply, 0, sizeof(*reply));

    if (operation != CS_SHARE_OP_QR_INLINE &&
        operation != CS_SHARE_OP_GENERATE_INLINE) {
        reply->code = CS_SHARE_REPLY_INVALID;
        snprintf(reply->message, sizeof(reply->message),
                 "Unsupported inline URL operation.");
        return 1;
    }

    if (!url || !url[0]) {
        reply->code = CS_SHARE_REPLY_INVALID;
        snprintf(reply->message, sizeof(reply->message),
                 operation == CS_SHARE_OP_QR_INLINE
                     ? "Cannot generate a QR code from an empty URL."
                     : "Cannot shorten an empty URL.");
        return 1;
    }

    size_t payload_size = strlen(url);
    if (payload_size > CS_SHARE_INLINE_MAX) {
        reply->code = CS_SHARE_REPLY_INVALID;
        snprintf(reply->message, sizeof(reply->message),
                 operation == CS_SHARE_OP_QR_INLINE
                     ? "This URL is too long for an inline QR request."
                     : "This URL is too long for an inline share request.");
        return 1;
    }

    int fd = open_share_socket();
    if (fd < 0) return 0;

    CsShareRequest request = {
        .version = CS_SHARE_PROTOCOL_VERSION,
        .operation = operation,
        .item_count = 0,
        .payload_size = (uint32_t)payload_size,
    };

    int ok = write_full_fd(fd, &request, sizeof(request)) &&
             write_full_fd(fd, url, payload_size) &&
             read_full_fd(fd, reply, sizeof(*reply));
    close(fd);
    return ok;
}

static int clip_is_shareable(const Clip *clip, int *is_url_only) {
    if (!clip) return 0;
    if (clip->type == CS_TYPE_TEXT) {
        if (is_url_only) *is_url_only = 0;
        return 1;
    }
    if (clip->type == CS_TYPE_URL ||
        (clip->type == CS_TYPE_MULTI && cs_mime_is_multi_url(clip->mime_type))) {
        if (is_url_only) *is_url_only = 1;
        return 1;
    }
    return 0;
}

int cs_ipc_collect_share_ids(const Clip *clips, int count,
                             CsShareOperation operation,
                             int64_t *ids_out, int capacity,
                             int *all_urls_out,
                             char *err_out, size_t err_sz) {
    set_ipc_msg(err_out, err_sz, "");
    if (all_urls_out) *all_urls_out = 0;
    if (!clips || count <= 0 || !ids_out || capacity <= 0) {
        set_ipc_msg(err_out, err_sz,
                    operation == CS_SHARE_OP_QR_CODE
                        ? "No QR-compatible item selected."
                        : "No shareable item selected.");
        return 0;
    }

    int out_n = 0;
    int all_urls = 1;
    int any_url = 0;

    for (int i = 0; i < count; i++) {
        int is_url_only = 0;
        if (operation == CS_SHARE_OP_QR_CODE &&
            clips[i].type == CS_TYPE_MULTI &&
            cs_mime_is_multi_url(clips[i].mime_type)) {
            set_ipc_msg(err_out, err_sz,
                        "Open the URL MULTI item and press Ctrl-R on one URL.");
            return -3;
        }
        if (!clip_is_shareable(&clips[i], &is_url_only)) {
            set_ipc_msg(err_out, err_sz,
                        operation == CS_SHARE_OP_QR_CODE
                            ? "Only TEXT and URL items can be encoded as QR."
                            : "Only TEXT, URL and URL MULTI items can be shared.");
            return -1;
        }
        if (out_n >= capacity) {
            set_ipc_msg(err_out, err_sz,
                        operation == CS_SHARE_OP_QR_CODE
                            ? "Too many items selected for QR generation."
                            : "Too many items selected for sharing.");
            return -2;
        }
        ids_out[out_n++] = clips[i].id;
        if (is_url_only) any_url = 1;
        else             all_urls = 0;
    }

    if (operation == CS_SHARE_OP_QR_CODE && out_n > 1 && any_url) {
        set_ipc_msg(err_out, err_sz,
                    "Multiple-item QR codes support TEXT items only.");
        return -4;
    }

    if (all_urls_out) *all_urls_out = all_urls;
    return out_n;
}

int cs_ipc_request_clips(const Clip *clips, int count,
                         CsShareOperation operation,
                         char *status_out, size_t status_sz) {
    set_ipc_msg(status_out, status_sz, "");

    int64_t clip_ids[CS_SHARE_MAX_ITEMS];
    int all_urls = 0;
    int item_count = cs_ipc_collect_share_ids(clips, count, operation,
                                              clip_ids, CS_SHARE_MAX_ITEMS,
                                              &all_urls, status_out, status_sz);
    if (item_count <= 0)
        return 0;

    const char *started_message;
    if (operation == CS_SHARE_OP_QR_CODE) {
        started_message = (item_count == 1)
            ? "Generating SVG QR code in background..."
            : "Generating SVG QR code from selected items...";
    } else {
        started_message = all_urls
            ? (item_count == 1
               ? "Shortening URL content in background..."
               : "Shortening selected URLs in background...")
            : "Creating paste from selected content in background...";
    }

    int fd = open_share_socket();
    if (fd < 0) {
        set_ipc_msg(status_out, status_sz,
                    "Background service unavailable. Is the daemon running?");
        return 0;
    }

    CsShareRequest request = {
        .version = CS_SHARE_PROTOCOL_VERSION,
        .operation = operation,
        .item_count = (uint32_t)item_count,
        .payload_size = 0,
    };
    CsShareReply reply;
    memset(&reply, 0, sizeof(reply));

    int ok = write_full_fd(fd, &request, sizeof(request)) &&
             write_full_fd(fd, clip_ids, (size_t)item_count * sizeof(clip_ids[0])) &&
             read_full_fd(fd, &reply, sizeof(reply));
    close(fd);

    if (!ok) {
        set_ipc_msg(status_out, status_sz, "Background service did not respond.");
        return 0;
    }

    if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
        set_ipc_msg(status_out, status_sz, started_message);
        return 1;
    }

    if (reply.message[0])
        set_ipc_msg(status_out, status_sz, reply.message);
    else
        set_ipc_msg(status_out, status_sz, "Background request was rejected.");
    return 0;
}
