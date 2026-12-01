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
 * common.h
 *
 */

#ifndef COMMON_H
#define COMMON_H

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>

#define CLIPSTAR_VERSION "1.0.1049"

#define CS_MAX_HISTORY  5000

#define CS_TYPE_TEXT    0
#define CS_TYPE_IMAGE   1
#define CS_TYPE_FILE    2
#define CS_TYPE_FOLDER  3
#define CS_TYPE_URL     4
#define CS_TYPE_MULTI   5

#define CS_MIME_MULTI_URL "application/x-clipstar-multi-url"

#define CS_PREVIEW_LEN  4096

#define CS_SHARE_PROTOCOL_VERSION 5U
#define CS_SHARE_SOCKET_NAME "clipstar-share.sock"
#define CS_SHARE_MESSAGE_LEN 192
#define CS_SHARE_MAX_ITEMS CS_MAX_HISTORY
#define CS_SHARE_INLINE_MAX 4096U
#define CS_QR_INLINE_MAX CS_SHARE_INLINE_MAX

typedef enum {
    CS_SHARE_OP_GENERATE        = 1,
    CS_SHARE_OP_QR_CODE         = 2,
    CS_SHARE_OP_QR_INLINE       = 3,
    CS_SHARE_OP_GENERATE_INLINE = 4
} CsShareOperation;

typedef enum {
    CS_SHARE_REPLY_ACCEPTED = 0,
    CS_SHARE_REPLY_BUSY     = 1,
    CS_SHARE_REPLY_INVALID  = 2,
    CS_SHARE_REPLY_ERROR    = 3
} CsShareReplyCode;

typedef struct {
    uint32_t version;
    uint32_t operation;
    uint32_t item_count;
    uint32_t payload_size;
} CsShareRequest;

typedef struct {
    int32_t code;
    char    message[CS_SHARE_MESSAGE_LEN];
} CsShareReply;

extern char g_db_path[1024];
extern char g_lock_dir[256];

void resolve_db_path(void);
void resolve_lock_dir(void);
int acquire_instance_lock(const char *lock_file);
int cs_instance_lock_is_held(const char *lock_file);
void cs_share_socket_path(char *buf, size_t buf_size);

typedef struct {
    const char *mime;
    const char *ext;
} CsMimeExt;

const char *cs_image_ext_for_mime(const char *mime_type);
int cs_image_mime_is_known(const char *mime_type);
int cs_mime_is_multi_url(const char *mime_type);

/*
 * Normalize a payload made exclusively of URLs. URLs may be separated by
 * any ASCII whitespace (spaces, tabs or line breaks); the returned payload
 * always stores one URL per line. Returns NULL when any non-URL token is
 * present. When allow_uri_comments is true, lines whose first non-space
 * character is '#' are ignored as text/uri-list comments.
 */
int cs_is_valid_url_line(const char *text);
char *cs_normalize_url_list_alloc(const char *text, int allow_uri_comments);
int cs_count_url_items(const char *normalized_urls);

void cs_db_ensure_app_state(sqlite3 *db);
void cs_db_ensure_link_metadata(sqlite3 *db);
void cs_db_ensure_activation_metadata(sqlite3 *db);
int cs_db_delete_expired_clips(sqlite3 *db, int64_t now);
void cs_db_set_active_clip_id(sqlite3 *db, long long id);
long long cs_db_get_active_clip_id(sqlite3 *db);

#endif
