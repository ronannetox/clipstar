/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * clipstar-share.c - TUI side of asynchronous share/QR IPC.
 */

#include "clipstar-internal.h"

static CsShareTracker g_share_tracker = {0};

void share_initialize_state(void) {
    cs_ipc_tracker_init(&g_share_tracker, &g_core);
    g_share_seen_event = g_share_tracker.seen_event;
}

int share_take_result_message(char *buf, size_t buf_size,
                              int *success_out,
                              int64_t *clip_id_out) {
    int got = cs_ipc_tracker_poll(&g_share_tracker, &g_core,
                                  buf, buf_size,
                                  success_out, clip_id_out);
    g_share_seen_event = g_share_tracker.seen_event;
    return got;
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

int send_inline_url_request(CsShareOperation operation,
                            const char *url,
                            CsShareReply *reply) {
    return cs_ipc_send_inline_url_request(operation, url, reply);
}

static void action_send_content_request(CsShareOperation operation) {
    if (g_nclips == 0 || g_cursor < 0 || g_cursor >= g_nclips) return;

    int has_selection = sel_count() > 0;
    int cap = has_selection ? sel_count() : 1;
    if (cap <= 0) return;

    Clip *batch = calloc((size_t)cap, sizeof(Clip));
    if (!batch) return;

    int count = 0;
    for (int i = 0; i < g_nclips && count < cap; i++) {
        if (has_selection && !sel_is_selected_idx(i)) continue;
        if (!has_selection && i != g_cursor) continue;
        batch[count++] = g_clips[i];
    }

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    cs_ipc_request_clips(batch, count, operation, status, sizeof(status));
    free(batch);

    if (status[0]) {
        char padded[CS_SHARE_MESSAGE_LEN];
        snprintf(padded, sizeof(padded), " %s ", status);
        set_status_msg(padded);
    }
}

void action_share_current(void) {
    action_send_content_request(CS_SHARE_OP_GENERATE);
}

void action_generate_qr_current(void) {
    action_send_content_request(CS_SHARE_OP_QR_CODE);
}
