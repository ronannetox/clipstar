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
 * clipstar-ipc.h
 *
 * UI-agnostic Unix-socket IPC client and SQLite app_state event tracker
 * for background Share (Ctrl-G) and QR (Ctrl-R) requests.
 */

#ifndef CLIPSTAR_IPC_H
#define CLIPSTAR_IPC_H

#include "clipstar-core.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int64_t seen_event;
} CsShareTracker;

void cs_ipc_tracker_init(CsShareTracker *tracker, CsCore *core);
int  cs_ipc_tracker_poll(CsShareTracker *tracker, CsCore *core,
                         char *msg_out, size_t msg_sz,
                         int *success_out, int64_t *clip_id_out);

/* Validates a list of selected/focused clips for a Share or QR operation.
 * Returns number of clip IDs written to ids_out (> 0) on success, or <= 0
 * with a user-facing reason written to err_out. */
int cs_ipc_collect_share_ids(const Clip *clips, int count,
                             CsShareOperation operation,
                             int64_t *ids_out, int capacity,
                             int *all_urls_out,
                             char *err_out, size_t err_sz);

/* Sends a clip-ID batch Share/QR request to the daemon over Unix socket.
 * Returns 1 if the daemon accepted the request, 0 otherwise, writing a
 * user-facing status message to status_out. */
int cs_ipc_request_clips(const Clip *clips, int count,
                         CsShareOperation operation,
                         char *status_out, size_t status_sz);

/* Sends an inline URL Share/QR request (used inside URL MULTI dialogs).
 * Returns 1 if IPC completed (check reply->code), 0 if socket unavailable. */
int cs_ipc_send_inline_url_request(CsShareOperation operation,
                                   const char *url,
                                   CsShareReply *reply);

#endif
