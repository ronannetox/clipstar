/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * clipstar-share.c - TUI side of asynchronous share/QR IPC.
 */

#include "clipstar-internal.h"

static int64_t db_get_app_state_int64(const char *key, int64_t fallback) {
    if (!g_db || !key) return fallback;

    sqlite3_stmt *stmt = NULL;
    int64_t value = fallback;
    if (sqlite3_prepare_v2(g_db,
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

static char *db_get_app_state_text_alloc(const char *key) {
    if (!g_db || !key) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *value = NULL;
    if (sqlite3_prepare_v2(g_db,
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

static void db_set_app_state_int64(const char *key, int64_t value) {
    if (!g_db || !key) return;

    char text[32];
    snprintf(text, sizeof(text), "%" PRId64, value);

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO app_state(key, value) VALUES(?, ?) "
        "ON CONFLICT(key) DO UPDATE SET value = excluded.value;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 2, text, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
}

void share_initialize_state(void) {
    int64_t event_id = db_get_app_state_int64("share_event_id", 0);
    int64_t ack_id = db_get_app_state_int64("share_event_ack", 0);
    int64_t notified_id = db_get_app_state_int64("share_event_notified", 0);

    if (event_id > ack_id && event_id > notified_id)
        g_share_seen_event = ack_id;
    else
        g_share_seen_event = event_id;

    if (event_id > 0 && event_id <= notified_id && ack_id < event_id)
        db_set_app_state_int64("share_event_ack", event_id);
}

int share_take_result_message(char *buf, size_t buf_size,
                                     int *success_out,
                                     int64_t *clip_id_out) {
    if (buf && buf_size > 0) buf[0] = '\0';
    if (success_out) *success_out = 0;
    if (clip_id_out) *clip_id_out = -1;

    int64_t event_id = db_get_app_state_int64("share_event_id", 0);
    if (event_id <= g_share_seen_event) return 0;

    int success = db_get_app_state_int64("share_success", 0) != 0;
    int64_t clip_id = db_get_app_state_int64("share_result_clip_id", -1);
    int64_t notified_id = db_get_app_state_int64("share_event_notified", 0);

    /* Even when a desktop notification won a transient lock race, consume the
       completion metadata so the live TUI can still reload and reveal the
       generated history item. Avoid only duplicating the message itself. */
    if (event_id > notified_id) {
        char *message = db_get_app_state_text_alloc("share_message");
        if (message && message[0] && buf && buf_size > 0)
            snprintf(buf, buf_size, "%s", message);
        free(message);
    }

    if (success_out) *success_out = success;
    if (clip_id_out) *clip_id_out = clip_id;

    g_share_seen_event = event_id;
    db_set_app_state_int64("share_event_ack", event_id);
    return 1;
}

void share_queue_completion(int success, int64_t clip_id,
                                   const char *message) {
    g_share_completion_pending = 1;
    g_share_completion_success = success;
    g_share_completion_clip_id = clip_id;
    g_share_completion_deadline_ms = monotonic_ms() + 4000;
    snprintf(g_share_completion_message,
             sizeof(g_share_completion_message), "%s",
             message ? message : "");

    if (g_share_completion_message[0])
        set_status_msg(g_share_completion_message);
}

static void share_leave_search_for_result(void) {
    g_search_query[0] = '\0';
    g_search_len = 0;
    g_search_pos = 0;
    g_search_view_start_byte = 0;
    g_search_active = 0;
    g_search_restore_valid = 0;
    g_search_restore_cursor = 0;
    g_search_restore_offset = 0;
    g_search_restore_id = -1;
    clear_selection();
}

void share_apply_pending_completion(void) {
    if (!g_share_completion_pending) return;

    if (!g_share_completion_success || g_share_completion_clip_id <= 0) {
        g_share_completion_pending = 0;
        return;
    }

    if (g_search_active || g_search_query[0])
        share_leave_search_for_result();
    else
        clear_selection();

    int loaded = clips_load();
    int index = loaded ? clip_index_by_id(g_share_completion_clip_id) : -1;
    if (index < 0) {
        if (monotonic_ms() < g_share_completion_deadline_ms)
            return;

        g_share_completion_pending = 0;
        return;
    }

    g_cursor = index;
    int page = LINES - 3;
    if (page < 1) page = 1;
    int max_offset = g_nclips - page;
    if (max_offset < 0) max_offset = 0;
    g_offset = index;
    if (g_offset > max_offset) g_offset = max_offset;
    if (g_offset < 0) g_offset = 0;

    detail_debounce_reset(&g_normal_detail, g_share_completion_clip_id);
    detail_debounce_reset(&g_search_detail, g_share_completion_clip_id);
    expiry_focus_reset(&g_normal_expiry, g_share_completion_clip_id);
    expiry_focus_reset(&g_search_expiry, g_share_completion_clip_id);
    marquee_note_activity(&g_footer_marquee);
    g_share_completion_pending = 0;
}

void share_poll_result(void) {
    char message[CS_SHARE_MESSAGE_LEN] = {0};
    int success = 0;
    int64_t clip_id = -1;
    if (share_take_result_message(message, sizeof(message),
                                  &success, &clip_id)) {
        share_queue_completion(success, clip_id, message);
    }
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

int send_inline_url_request(CsShareOperation operation,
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

    char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    cs_share_socket_path(socket_path, sizeof(socket_path));
    if (!socket_path[0]) return 0;

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;

    struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(addr.sun_path)) {
        close(fd);
        return 0;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return 0;
    }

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
        (clip->type == CS_TYPE_MULTI &&
         cs_mime_is_multi_url(clip->mime_type))) {
        if (is_url_only) *is_url_only = 1;
        return 1;
    }

    return 0;
}

static int collect_share_ids(int64_t *ids, int capacity,
                             CsShareOperation operation,
                             int *all_urls_out) {
    if (!ids || capacity <= 0 || g_nclips <= 0)
        return 0;

    int count = 0;
    int all_urls = 1;
    int any_url = 0;
    int has_selection = sel_count() > 0;

    for (int i = 0; i < g_nclips; i++) {
        if (has_selection && !sel_is_selected_idx(i))
            continue;
        if (!has_selection && i != g_cursor)
            continue;

        int is_url_only = 0;
        if (operation == CS_SHARE_OP_QR_CODE &&
            g_clips[i].type == CS_TYPE_MULTI &&
            cs_mime_is_multi_url(g_clips[i].mime_type))
            return -3;

        if (!clip_is_shareable(&g_clips[i], &is_url_only))
            return -1;

        if (count >= capacity)
            return -2;

        ids[count++] = g_clips[i].id;
        if (is_url_only)
            any_url = 1;
        else
            all_urls = 0;
    }

    /* A single URL is unambiguous and remains supported.  When several
       items are encoded together, however, every item must be plain TEXT;
       mixing URLs with text (or encoding several URLs as one payload) can
       make QR readers interpret the result inconsistently. */
    if (operation == CS_SHARE_OP_QR_CODE && count > 1 && any_url)
        return -4;

    if (all_urls_out)
        *all_urls_out = all_urls;
    return count;
}

static void action_send_content_request(CsShareOperation operation) {
    if (g_nclips == 0 || g_cursor < 0 || g_cursor >= g_nclips) return;

    int64_t clip_ids[CS_SHARE_MAX_ITEMS];
    int all_urls = 0;
    int item_count = collect_share_ids(clip_ids, CS_SHARE_MAX_ITEMS,
                                       operation, &all_urls);

    if (item_count == -3) {
        set_status_msg(" Open the URL MULTI item and press Ctrl-R on one URL. ");
        return;
    }
    if (item_count == -4) {
        set_status_msg(" Multiple-item QR codes support TEXT items only. ");
        return;
    }
    if (item_count == -1) {
        set_status_msg(operation == CS_SHARE_OP_QR_CODE
            ? " Only TEXT and URL items can be encoded as QR. "
            : " Only TEXT, URL and URL MULTI items can be shared. ");
        return;
    }
    if (item_count == -2) {
        set_status_msg(operation == CS_SHARE_OP_QR_CODE
            ? " Too many items selected for QR generation. "
            : " Too many items selected for sharing. ");
        return;
    }
    if (item_count <= 0) {
        set_status_msg(operation == CS_SHARE_OP_QR_CODE
            ? " No QR-compatible item selected. "
            : " No shareable item selected. ");
        return;
    }

    const char *started_message;
    if (operation == CS_SHARE_OP_QR_CODE) {
        started_message = item_count == 1
            ? " Generating SVG QR code in background... "
            : " Generating SVG QR code from selected items... ";
    } else {
        started_message = all_urls
            ? (item_count == 1
               ? " Shortening URL content in background... "
               : " Shortening selected URLs in background... ")
            : " Creating paste from selected content in background... ";
    }

    char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    cs_share_socket_path(socket_path, sizeof(socket_path));
    if (!socket_path[0]) {
        set_status_msg(" Sharing socket path is unavailable. ");
        return;
    }

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        set_status_msg(" Cannot contact background service. ");
        return;
    }

    struct timeval timeout = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(addr.sun_path)) {
        close(fd);
        set_status_msg(" Background service socket path is too long. ");
        return;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        set_status_msg(" Background service unavailable. Is the daemon running? ");
        return;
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
             write_full_fd(fd, clip_ids,
                           (size_t)item_count * sizeof(clip_ids[0])) &&
             read_full_fd(fd, &reply, sizeof(reply));
    close(fd);

    if (!ok) {
        set_status_msg(" Background service did not respond. ");
        return;
    }

    if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
        set_status_msg(started_message);
    } else if (reply.message[0]) {
        set_status_msg(reply.message);
    } else {
        set_status_msg(" Background request was rejected. ");
    }
}

void action_share_current(void) {
    action_send_content_request(CS_SHARE_OP_GENERATE);
}

void action_generate_qr_current(void) {
    action_send_content_request(CS_SHARE_OP_QR_CODE);
}

