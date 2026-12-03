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
 * clipstar-ops.c
 *
 * UI-agnostic domain operations shared by the ncurses TUI and GTK4 GUI.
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

#include "clipstar-ops.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void set_out_msg(char *out, size_t sz, const char *msg) {
    if (out && sz > 0)
        snprintf(out, sz, "%s", msg ? msg : "");
}

int cs_ops_check_files_exist(const char *text) {
    if (!text || !text[0]) return 0;

    char *copy = strdup(text);
    if (!copy) return 0;

    int all_exist = 1;
    int checked_any = 0;
    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);

    while (line) {
        line = cs_trim_file_line(line);

        if (!line || !line[0] || cs_is_file_payload_header_line(line)) {
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        char *path = cs_file_line_to_path_alloc(line);
        if (!path || !path[0]) {
            free(path);
            all_exist = 0;
            break;
        }

        checked_any = 1;
        if (access(path, F_OK) != 0) {
            all_exist = 0;
            free(path);
            break;
        }

        free(path);
        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);
    return checked_any && all_exist;
}

char *cs_ops_first_file_path_from_payload_alloc(const char *text) {
    if (!text || !text[0]) return NULL;

    char *copy = strdup(text);
    if (!copy) return NULL;

    char *result = NULL;
    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);

    while (line) {
        line = cs_trim_file_line(line);

        if (line && line[0] && !cs_is_file_payload_header_line(line)) {
            result = cs_file_line_to_path_alloc(line);
            break;
        }

        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);
    return result;
}

int cs_ops_count_file_paths_in_payload(const char *text) {
    if (!text || !text[0]) return 0;

    char *copy = strdup(text);
    if (!copy) return 0;

    int count = 0;
    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);

    while (line) {
        line = cs_trim_file_line(line);

        if (line && line[0] && !cs_is_file_payload_header_line(line))
            count++;

        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);
    return count;
}

char **cs_ops_file_paths_from_payload_alloc(const char *text, int *out_count) {
    if (out_count) *out_count = 0;
    if (!text || !text[0]) return NULL;

    int cap = 8;
    int count = 0;
    char **paths = calloc((size_t)cap, sizeof(char *));
    if (!paths) return NULL;

    char *copy = strdup(text);
    if (!copy) {
        free(paths);
        return NULL;
    }

    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);

    while (line) {
        line = cs_trim_file_line(line);

        if (line && line[0] && !cs_is_file_payload_header_line(line)) {
            char *path = cs_file_line_to_path_alloc(line);
            if (path && path[0]) {
                if (count >= cap) {
                    cap *= 2;
                    char **tmp = realloc(paths, (size_t)cap * sizeof(char *));
                    if (!tmp) {
                        free(path);
                        break;
                    }
                    paths = tmp;
                }
                paths[count++] = path;
            } else {
                free(path);
            }
        }

        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);

    if (count == 0) {
        free(paths);
        return NULL;
    }

    if (out_count) *out_count = count;
    return paths;
}

char **cs_ops_url_list_from_text_alloc(const char *text, int *out_count) {
    if (out_count) *out_count = 0;
    if (!text || !text[0]) return NULL;

    int cap = 8;
    int count = 0;
    char **urls = calloc((size_t)cap, sizeof(char *));
    if (!urls) return NULL;

    char *copy = strdup(text);
    if (!copy) {
        free(urls);
        return NULL;
    }

    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);

    while (line) {
        line = cs_trim_file_line(line);

        if (line && line[0]) {
            if (count >= cap) {
                cap *= 2;
                char **tmp = realloc(urls, (size_t)cap * sizeof(char *));
                if (!tmp) break;
                urls = tmp;
            }

            urls[count] = strdup(line);
            if (urls[count]) count++;
        }

        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);

    if (count == 0) {
        free(urls);
        return NULL;
    }

    if (out_count) *out_count = count;
    return urls;
}

void cs_ops_free_string_list(char **items, int count) {
    if (!items) return;
    for (int i = 0; i < count; i++)
        free(items[i]);
    free(items);
}

void cs_ops_remove_string_from_list(char **items, int *count, int idx) {
    if (!items || !count || idx < 0 || idx >= *count) return;

    free(items[idx]);
    for (int i = idx; i + 1 < *count; i++)
        items[i] = items[i + 1];
    items[*count - 1] = NULL;
    (*count)--;
}

int cs_ops_path_type_from_path(const char *path) {
    struct stat st;
    if (path && stat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return CS_TYPE_FOLDER;
        return CS_TYPE_FILE;
    }
    return -1;
}

int cs_ops_clip_path_stats(CsCore *core, const Clip *c,
                           int *out_valid, int *out_missing) {
    if (out_valid) *out_valid = 0;
    if (out_missing) *out_missing = 0;
    if (!core || !c) return 0;

    if (cs_clip_is_multi_url(c) ||
        (c->type != CS_TYPE_FILE &&
         c->type != CS_TYPE_FOLDER &&
         c->type != CS_TYPE_MULTI)) {
        return 0;
    }

    char *text = cs_core_get_text_alloc(core, c->id);
    if (!text) return 0;

    int count = 0;
    char **paths = cs_ops_file_paths_from_payload_alloc(text, &count);
    free(text);

    if (!paths || count <= 0) {
        cs_ops_free_string_list(paths, count);
        return 0;
    }

    int valid = 0;
    int missing = 0;
    for (int i = 0; i < count; i++) {
        if (cs_ops_path_type_from_path(paths[i]) < 0)
            missing++;
        else
            valid++;
    }

    cs_ops_free_string_list(paths, count);

    if (out_valid) *out_valid = valid;
    if (out_missing) *out_missing = missing;
    return count;
}

int cs_ops_clip_has_missing_path(CsCore *core, const Clip *c) {
    int valid = 0, missing = 0;
    cs_ops_clip_path_stats(core, c, &valid, &missing);
    (void)valid;
    return missing > 0;
}

int cs_ops_clip_all_paths_missing(CsCore *core, const Clip *c) {
    int valid = 0, missing = 0;
    int total = cs_ops_clip_path_stats(core, c, &valid, &missing);
    return total > 0 && missing > 0 && valid == 0;
}

int cs_ops_multi_paths_count_valid(char **paths, int count) {
    int valid = 0;
    if (!paths || count <= 0) return 0;
    for (int i = 0; i < count; i++) {
        if (cs_ops_path_type_from_path(paths[i]) >= 0)
            valid++;
    }
    return valid;
}

int cs_ops_multi_paths_count_missing(char **paths, int count) {
    int missing = 0;
    if (!paths || count <= 0) return 0;
    for (int i = 0; i < count; i++) {
        if (cs_ops_path_type_from_path(paths[i]) < 0)
            missing++;
    }
    return missing;
}

int cs_ops_multi_paths_all_missing(char **paths, int count) {
    return count > 0 && cs_ops_multi_paths_count_valid(paths, count) == 0;
}

static int cs_trimmed_text_equals(const char *left, const char *right) {
    if (!left || !right) return 0;

    const char *ls = left;
    const char *rs = right;
    while (*ls == ' ' || *ls == '\t' || *ls == '\r' || *ls == '\n') ls++;
    while (*rs == ' ' || *rs == '\t' || *rs == '\r' || *rs == '\n') rs++;

    const char *le = ls + strlen(ls);
    const char *re = rs + strlen(rs);
    while (le > ls && (le[-1] == ' ' || le[-1] == '\t' || le[-1] == '\r' || le[-1] == '\n')) le--;
    while (re > rs && (re[-1] == ' ' || re[-1] == '\t' || re[-1] == '\r' || re[-1] == '\n')) re--;

    size_t llen = (size_t)(le - ls);
    size_t rlen = (size_t)(re - rs);
    return llen == rlen && memcmp(ls, rs, llen) == 0;
}

int cs_ops_multi_entry_is_pinned(CsCore *core, const char *item, int is_url_list) {
    if (!core || !core->db || !item || !item[0]) return 0;

    sqlite3_stmt *stmt = NULL;
    const char *sql = is_url_list
        ? "SELECT text FROM clips WHERE starred = 1 AND type = ?;"
        : "SELECT text FROM clips WHERE starred = 1 AND type IN (?, ?);";

    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return 0;

    if (is_url_list) {
        sqlite3_bind_int(stmt, 1, CS_TYPE_URL);
    } else {
        sqlite3_bind_int(stmt, 1, CS_TYPE_FILE);
        sqlite3_bind_int(stmt, 2, CS_TYPE_FOLDER);
    }

    int pinned = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char *text = (const char *)sqlite3_column_text(stmt, 0);
        if (!text) continue;

        if (is_url_list) {
            if (cs_trimmed_text_equals(text, item)) {
                pinned = 1;
                break;
            }
        } else {
            char *path = cs_ops_first_file_path_from_payload_alloc(text);
            if (path) {
                pinned = strcmp(path, item) == 0;
                free(path);
                if (pinned) break;
            }
        }
    }

    sqlite3_finalize(stmt);
    return pinned;
}

int cs_ops_multi_selection_contains_pinned(CsCore *core, char **items, int count,
                                           const int *selected, int is_url_list) {
    if (!core || !items || !selected || count <= 0) return 0;
    for (int i = 0; i < count; i++) {
        if (selected[i] && cs_ops_multi_entry_is_pinned(core, items[i], is_url_list))
            return 1;
    }
    return 0;
}

static const char *cs_basename_or_path(const char *path) {
    if (!path || !path[0]) return "(empty)";
    const char *slash = strrchr(path, '/');
    if (slash && slash[1]) return slash + 1;
    return path;
}

static char *cs_join_lines_alloc(char **items, int count) {
    if (!items || count <= 0) return NULL;

    size_t cap = 256;
    size_t pos = 0;
    char *raw = malloc(cap);
    if (!raw) return NULL;
    raw[0] = '\0';

    for (int i = 0; i < count; i++) {
        if (!items[i] || !items[i][0]) continue;
        size_t len = strlen(items[i]);
        if (pos + len + 2 > cap) {
            cap = (pos + len + 2) * 2;
            char *tmp = realloc(raw, cap);
            if (!tmp) { free(raw); return NULL; }
            raw = tmp;
        }
        memcpy(raw + pos, items[i], len);
        pos += len;
        if (i + 1 < count) raw[pos++] = '\n';
        raw[pos] = '\0';
    }

    if (pos == 0) {
        free(raw);
        return NULL;
    }
    return raw;
}

static char *cs_file_preview_from_paths_alloc(char **paths, int count) {
    if (!paths || count <= 0) return strdup("(empty)");
    const char *base = cs_basename_or_path(paths[0]);
    char buf[256];
    if (count > 1)
        snprintf(buf, sizeof(buf), "%s (+%d)", base, count - 1);
    else
        snprintf(buf, sizeof(buf), "%s", base);
    return strdup(buf);
}

static char *cs_url_preview_from_items_alloc(char **urls, int count) {
    if (!urls || count <= 0 || !urls[0] || !urls[0][0])
        return strdup("(empty)");
    char buf[256];
    size_t first_len = strlen(urls[0]);
    int shown_len = (int)(first_len > 180 ? 180 : first_len);
    if (count > 1)
        snprintf(buf, sizeof(buf), "%.*s (+%d)", shown_len, urls[0], count - 1);
    else
        snprintf(buf, sizeof(buf), "%.*s", shown_len, urls[0]);
    return strdup(buf);
}

int cs_ops_update_file_clip_paths(CsCore *core, int64_t clip_id,
                                  char **paths, int count) {
    if (!core || !core->db || clip_id < 0) return 0;

    if (count <= 0)
        return cs_core_delete_clip(core, clip_id);

    char *raw = cs_join_lines_alloc(paths, count);
    if (!raw) return 0;

    size_t payload_len = 0;
    char *payload = cs_build_gnome_file_payload(raw, &payload_len);
    free(raw);
    if (!payload || payload_len == 0) {
        free(payload);
        return 0;
    }

    int type = CS_TYPE_MULTI;
    if (count == 1) {
        int ptype = cs_ops_path_type_from_path(paths[0]);
        type = (ptype == CS_TYPE_FOLDER) ? CS_TYPE_FOLDER : CS_TYPE_FILE;
    }

    char *preview = cs_file_preview_from_paths_alloc(paths, count);
    if (!preview) {
        free(payload);
        return 0;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "UPDATE clips SET type = ?, text = ?, blob = NULL, "
        "mime_type = ?, preview = ? WHERE id = ?;";

    int ok = 0;
    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, type);
        sqlite3_bind_text(stmt, 2, payload, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, "x-special/gnome-copied-files", -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 4, preview, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 5, clip_id);
        sqlite3_step(stmt);
        ok = sqlite3_changes(core->db) > 0;
        sqlite3_finalize(stmt);
    }

    free(preview);
    free(payload);

    if (ok) {
        /* clips_fts_au trigger already keeps clips_fts synchronized on UPDATE */
        cs_core_invalidate(core);
    }
    return ok;
}

int cs_ops_update_url_clip_items(CsCore *core, int64_t clip_id,
                                 char **urls, int count) {
    if (!core || !core->db || clip_id < 0) return 0;

    if (count <= 0)
        return cs_core_delete_clip(core, clip_id);

    char *text = cs_join_lines_alloc(urls, count);
    if (!text) return 0;

    int type = (count > 1) ? CS_TYPE_MULTI : CS_TYPE_URL;
    const char *mime_type = (count > 1)
        ? CS_MIME_MULTI_URL
        : "text/plain;charset=utf-8";

    char *preview = cs_url_preview_from_items_alloc(urls, count);
    if (!preview) {
        free(text);
        return 0;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "UPDATE clips SET type = ?, text = ?, blob = NULL, "
        "mime_type = ?, preview = ? WHERE id = ?;";

    int ok = 0;
    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, type);
        sqlite3_bind_text(stmt, 2, text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, mime_type, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 4, preview, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 5, clip_id);
        sqlite3_step(stmt);
        ok = sqlite3_changes(core->db) > 0;
        sqlite3_finalize(stmt);
    }

    free(preview);
    free(text);

    if (ok) {
        /* clips_fts_au trigger already keeps clips_fts synchronized on UPDATE */
        cs_core_invalidate(core);
    }
    return ok;
}

static int copy_path_array_to_clipboard(char **paths, int count) {
    if (!paths || count <= 0) return 0;

    char *raw = cs_join_lines_alloc(paths, count);
    if (!raw) return 0;

    size_t gnome_len = 0;
    char *gnome_payload = cs_build_gnome_file_payload(raw, &gnome_len);
    free(raw);
    if (!gnome_payload || gnome_len == 0) {
        free(gnome_payload);
        return 0;
    }

    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    int ok = cs_clipboard_pipe(gnome_payload, (int)gnome_len,
                               "x-special/gnome-copied-files",
                               wayland_display, x_display);
    if (!ok) {
        const char *uri_start = strchr(gnome_payload, '\n');
        if (uri_start && uri_start[1]) {
            uri_start++;
            size_t uri_len = gnome_len - (size_t)(uri_start - gnome_payload);
            ok = cs_clipboard_pipe(uri_start, (int)uri_len, "text/uri-list",
                                   wayland_display, x_display);
        }
    }

    free(gnome_payload);
    return ok;
}

static int copy_url_array_to_clipboard(CsCore *core, char **urls, int count) {
    if (!core || !urls || count <= 0) return 0;

    char *text = cs_join_lines_alloc(urls, count);
    if (!text) return 0;

    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    if (count > 1)
        cs_core_set_multi_url_guard(core, text);
    else
        cs_core_clear_multi_url_guard(core);

    int ok = cs_clipboard_pipe(text, (int)strlen(text),
                               "text/plain;charset=utf-8",
                               wayland_display, x_display);
    if (!ok)
        cs_core_clear_multi_url_guard(core);

    free(text);
    return ok;
}

int cs_ops_copy_multi_clip_valid_paths(CsCore *core, int64_t clip_id,
                                       int *out_valid, int *out_missing) {
    if (out_valid) *out_valid = 0;
    if (out_missing) *out_missing = 0;
    if (!core || clip_id < 0) return 0;

    char *txt = cs_core_get_text_alloc(core, clip_id);
    if (!txt) return 0;

    int count = 0;
    char **paths = cs_ops_file_paths_from_payload_alloc(txt, &count);
    free(txt);
    if (!paths || count <= 0) {
        cs_ops_free_string_list(paths, count);
        return 0;
    }

    char **valid_paths = calloc((size_t)count, sizeof(char *));
    if (!valid_paths) {
        cs_ops_free_string_list(paths, count);
        return 0;
    }

    int valid = 0, missing = 0;
    for (int i = 0; i < count; i++) {
        if (cs_ops_path_type_from_path(paths[i]) >= 0)
            valid_paths[valid++] = paths[i];
        else
            missing++;
    }

    if (out_valid) *out_valid = valid;
    if (out_missing) *out_missing = missing;

    int ok = 0;
    if (valid > 0)
        ok = copy_path_array_to_clipboard(valid_paths, valid);

    free(valid_paths);
    cs_ops_free_string_list(paths, count);
    return ok;
}

static int sel_count_arr(const int *selected, int count) {
    int n = 0;
    if (!selected || count <= 0) return 0;
    for (int i = 0; i < count; i++)
        if (selected[i]) n++;
    return n;
}

int cs_ops_copy_multi_paths(CsCore *core, char **paths, int count,
                            const int *selected, int cursor,
                            int *out_copied_count, int *out_missing_count) {
    (void)core;
    if (out_copied_count) *out_copied_count = 0;
    if (out_missing_count) *out_missing_count = 0;
    if (!paths || count <= 0) return 0;

    int selected_count = sel_count_arr(selected, count);
    int target_count = selected_count > 0 ? selected_count : 1;
    if (selected_count == 0 && (cursor < 0 || cursor >= count))
        return 0;

    char **copy_paths = calloc((size_t)target_count, sizeof(char *));
    if (!copy_paths) return 0;

    int pos = 0, missing = 0;
    if (selected_count > 0) {
        for (int i = 0; i < count; i++) {
            if (!selected[i]) continue;
            if (cs_ops_path_type_from_path(paths[i]) < 0) {
                missing++;
                continue;
            }
            copy_paths[pos++] = paths[i];
        }
    } else {
        if (cs_ops_path_type_from_path(paths[cursor]) < 0)
            missing = 1;
        else
            copy_paths[pos++] = paths[cursor];
    }

    if (out_missing_count) *out_missing_count = missing;
    if (missing > 0 || pos <= 0) {
        free(copy_paths);
        return 0;
    }

    int ok = copy_path_array_to_clipboard(copy_paths, pos);
    free(copy_paths);
    if (ok && out_copied_count) *out_copied_count = pos;
    return ok;
}

int cs_ops_copy_multi_urls(CsCore *core, char **urls, int count,
                           const int *selected, int cursor,
                           int *out_copied_count) {
    if (out_copied_count) *out_copied_count = 0;
    if (!core || !urls || count <= 0) return 0;

    int selected_count = sel_count_arr(selected, count);
    int target_count = selected_count > 0 ? selected_count : 1;
    if (selected_count == 0 && (cursor < 0 || cursor >= count))
        return 0;

    char **copy_urls = calloc((size_t)target_count, sizeof(char *));
    if (!copy_urls) return 0;

    int pos = 0;
    if (selected_count > 0) {
        for (int i = 0; i < count; i++) {
            if (selected[i]) copy_urls[pos++] = urls[i];
        }
    } else {
        copy_urls[pos++] = urls[cursor];
    }

    int ok = copy_url_array_to_clipboard(core, copy_urls, pos);
    free(copy_urls);
    if (ok && out_copied_count) *out_copied_count = pos;
    return ok;
}

int cs_ops_copy_clips(CsCore *core, const Clip *clips, int count,
                      char *status_out, size_t status_sz) {
    set_out_msg(status_out, status_sz, "");
    if (!core || !clips || count <= 0) return 0;

    if (count == 1) {
        const Clip *c = &clips[0];
        if (c->type == CS_TYPE_MULTI && !cs_clip_is_multi_url(c)) {
            int valid = 0, missing = 0;
            if (cs_ops_clip_all_paths_missing(core, c)) {
                set_out_msg(status_out, status_sz, "Cannot copy: all items no longer exist.");
                return 0;
            }
            if (cs_ops_clip_has_missing_path(core, c)) {
                int ok = cs_ops_copy_multi_clip_valid_paths(core, c->id, &valid, &missing);
                if (!ok || valid <= 0) {
                    set_out_msg(status_out, status_sz, "Cannot copy: all items no longer exist.");
                    return 0;
                }
                cs_core_touch_clip(core, c->id);
                set_out_msg(status_out, status_sz, "Copied valid items; some items are missing.");
                return 1;
            }
        } else if (c->type == CS_TYPE_FILE || c->type == CS_TYPE_FOLDER) {
            char *txt = cs_core_get_text_alloc(core, c->id);
            int ok = cs_ops_check_files_exist(txt);
            free(txt);
            if (!ok) {
                set_out_msg(status_out, status_sz, "Cannot copy: file or folder no longer exists.");
                return 0;
            }
        }

        cs_core_touch_clip(core, c->id);
        return cs_core_clipboard_set(core, c->id, c->type,
                                     c->mime_type ? c->mime_type : "");
    }

    int has_text = 0, has_url = 0, has_file = 0, has_img = 0;
    for (int i = 0; i < count; i++) {
        int type = cs_core_get_type(core, clips[i].id);
        if (type == CS_TYPE_TEXT) has_text = 1;
        else if (type == CS_TYPE_URL) has_url = 1;
        else if (type == CS_TYPE_MULTI) {
            char *mime = cs_core_get_mime_type_alloc(core, clips[i].id);
            if (cs_mime_is_multi_url(mime)) has_url = 1;
            else                            has_file = 1;
            free(mime);
        }
        else if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER) has_file = 1;
        else if (type == CS_TYPE_IMAGE) has_img = 1;
    }

    if (has_img) {
        set_out_msg(status_out, status_sz, "Cannot copy multiple items if one is an IMAGE.");
        return 0;
    }
    if ((has_text || has_url) && has_file) {
        set_out_msg(status_out, status_sz, "Cannot copy mixed TEXT/URL and FILE/FOLDER types.");
        return 0;
    }

    if (has_file) {
        int selected_has_missing_multi = 0;
        for (int i = 0; i < count; i++) {
            int type = cs_core_get_type(core, clips[i].id);
            if (type == CS_TYPE_MULTI) {
                Clip tmp = {0};
                tmp.id = clips[i].id;
                tmp.type = CS_TYPE_MULTI;
                if (cs_ops_clip_all_paths_missing(core, &tmp)) {
                    set_out_msg(status_out, status_sz,
                                "Cannot copy: one or more selected items no longer exist.");
                    return 0;
                }
                if (cs_ops_clip_has_missing_path(core, &tmp))
                    selected_has_missing_multi = 1;
                continue;
            }
            if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER) {
                char *txt = cs_core_get_text_alloc(core, clips[i].id);
                int ok = cs_ops_check_files_exist(txt);
                free(txt);
                if (!ok) {
                    set_out_msg(status_out, status_sz,
                                "Cannot copy: One or more selected items no longer exist.");
                    return 0;
                }
            }
        }
        if (selected_has_missing_multi) {
            set_out_msg(status_out, status_sz,
                        "Copied valid items; some MULTI items have missing paths.");
        }
    }

    size_t buf_sz = 1024 * 64;
    char *buf = malloc(buf_sz);
    if (!buf) return 0;
    buf[0] = '\0';
    size_t pos = 0;

    for (int i = count - 1; i >= 0; i--) {
        char *txt = cs_core_get_text_alloc(core, clips[i].id);
        if (!txt) continue;

        int type = cs_core_get_type(core, clips[i].id);
        if (has_file && type == CS_TYPE_MULTI) {
            int path_count = 0;
            char **paths = cs_ops_file_paths_from_payload_alloc(txt, &path_count);
            for (int pidx = 0; pidx < path_count; pidx++) {
                if (cs_ops_path_type_from_path(paths[pidx]) < 0) continue;
                size_t len = strlen(paths[pidx]);
                if (pos + len + 2 > buf_sz) {
                    buf_sz = (pos + len + 2) * 2;
                    char *tmp = realloc(buf, buf_sz);
                    if (!tmp) {
                        cs_ops_free_string_list(paths, path_count);
                        free(buf);
                        free(txt);
                        return 0;
                    }
                    buf = tmp;
                }
                if (pos > 0) buf[pos++] = '\n';
                memcpy(buf + pos, paths[pidx], len);
                pos += len;
                buf[pos] = '\0';
            }
            cs_ops_free_string_list(paths, path_count);
        } else {
            size_t len = strlen(txt);
            if (pos + len + 2 > buf_sz) {
                buf_sz = (pos + len + 2) * 2;
                char *tmp = realloc(buf, buf_sz);
                if (!tmp) {
                    free(buf);
                    free(txt);
                    return 0;
                }
                buf = tmp;
            }
            if (pos > 0) buf[pos++] = '\n';
            memcpy(buf + pos, txt, len);
            pos += len;
            buf[pos] = '\0';
        }
        free(txt);
    }

    int ok = 0;
    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    if (has_file) {
        size_t gnome_len = 0;
        char *gnome_payload = cs_build_gnome_file_payload(buf, &gnome_len);
        if (gnome_payload) {
            ok = cs_clipboard_pipe(gnome_payload, (int)gnome_len,
                                   "x-special/gnome-copied-files",
                                   wayland_display, x_display);
            if (!ok) {
                const char *uri_start = strchr(gnome_payload, '\n');
                if (uri_start && uri_start[1]) {
                    uri_start++;
                    size_t uri_len = gnome_len - (size_t)(uri_start - gnome_payload);
                    ok = cs_clipboard_pipe(uri_start, (int)uri_len, "text/uri-list",
                                           wayland_display, x_display);
                }
            }
            free(gnome_payload);
        }
    } else if (has_url && !has_text) {
        cs_core_set_multi_url_guard(core, buf);
        ok = cs_clipboard_pipe(buf, (int)pos, "text/plain;charset=utf-8",
                               wayland_display, x_display);
        if (!ok)
            cs_core_clear_multi_url_guard(core);
    } else {
        ok = cs_clipboard_pipe(buf, (int)pos, "text/plain",
                               wayland_display, x_display);
    }

    free(buf);
    return ok;
}

CsEditResult cs_ops_save_edited_text(CsCore *core, int64_t clip_id,
                                     const char *original, const char *edited,
                                     int *out_new_type,
                                     char *status_out, size_t status_sz) {
    if (out_new_type) *out_new_type = CS_TYPE_TEXT;
    set_out_msg(status_out, status_sz, "");

    if (!core || !core->db || clip_id < 0 || !edited) {
        set_out_msg(status_out, status_sz, "Cannot save text: invalid state.");
        return CS_EDIT_ERR_INVALID;
    }

    if (original && strcmp(original, edited) == 0) {
        set_out_msg(status_out, status_sz, "Text closed without changes.");
        return CS_EDIT_NO_CHANGE;
    }

    if (cs_text_is_only_whitespace(edited)) {
        set_out_msg(status_out, status_sz, "Empty text was not saved.");
        return CS_EDIT_ERR_INVALID;
    }

    int was_active = (cs_db_get_active_clip_id(core->db) == clip_id);
    int new_type = CS_TYPE_TEXT;
    const char *new_mime = "text/plain;charset=utf-8";
    const char *stored_text = edited;
    char *normalized_urls = cs_normalize_url_list_alloc(edited, 0);
    char **url_items = NULL;
    int url_count = 0;
    int update_ok = 0;

    if (normalized_urls) {
        url_items = cs_ops_url_list_from_text_alloc(normalized_urls, &url_count);
        if (!url_items || url_count <= 0) {
            cs_ops_free_string_list(url_items, url_count);
            free(normalized_urls);
            set_out_msg(status_out, status_sz, "Cannot save text: URL classification failed.");
            return CS_EDIT_ERR_INVALID;
        }
        new_type = (url_count > 1) ? CS_TYPE_MULTI : CS_TYPE_URL;
        new_mime = (url_count > 1) ? CS_MIME_MULTI_URL : "text/plain;charset=utf-8";
        stored_text = normalized_urls;
        update_ok = cs_ops_update_url_clip_items(core, clip_id, url_items, url_count);
    } else {
        update_ok = cs_core_update_text_clip(core, clip_id, edited);
    }

    if (!update_ok) {
        cs_ops_free_string_list(url_items, url_count);
        free(normalized_urls);
        set_out_msg(status_out, status_sz, "Cannot save text: database update failed.");
        return CS_EDIT_ERR_INVALID;
    }

    int clipboard_ok = 1;
    if (was_active) {
        if (!cs_core_set_edited_text_guard(core, clip_id, stored_text) ||
            !cs_core_clipboard_set(core, clip_id, new_type, new_mime)) {
            cs_core_clear_edited_text_guard(core);
            clipboard_ok = 0;
        }
    }

    cs_ops_free_string_list(url_items, url_count);
    free(normalized_urls);

    if (out_new_type) *out_new_type = new_type;

    if (!clipboard_ok) {
        set_out_msg(status_out, status_sz,
                    "Item updated, but the active clipboard could not be refreshed.");
        return CS_EDIT_SAVED_NO_CLIPBOARD;
    }
    if (new_type == CS_TYPE_MULTI)
        set_out_msg(status_out, status_sz, "Text updated and converted to URL MULTI.");
    else if (new_type == CS_TYPE_URL)
        set_out_msg(status_out, status_sz, "Text updated and converted to URL.");
    else
        set_out_msg(status_out, status_sz, "Text updated successfully.");

    return CS_EDIT_SAVED;
}

char *cs_ops_write_image_to_temp_file_alloc(CsCore *core, int64_t id,
                                            const char *mime_type) {
    size_t nbytes = 0;
    unsigned char *data = cs_core_get_blob_alloc(core, id, &nbytes);
    if (!data || nbytes == 0) {
        free(data);
        return NULL;
    }

    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !dir[0]) dir = "/tmp";

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    char path[512];
    snprintf(path, sizeof(path), "%s/clipstar-image-%ld-%ld-%" PRId64 "%s",
             dir, (long)getpid(), (long)ts.tv_nsec, id,
             cs_image_ext_for_mime(mime_type));

    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0 && errno == EEXIST) {
        snprintf(path, sizeof(path), "%s/clipstar-image-%ld-%ld-%" PRId64 "-2%s",
                 dir, (long)getpid(), (long)time(NULL), id,
                 cs_image_ext_for_mime(mime_type));
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    }
    if (fd < 0) {
        free(data);
        return NULL;
    }

    const unsigned char *p = data;
    size_t rem = nbytes;
    int ok = 1;
    while (rem > 0) {
        ssize_t n = write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if (n == 0) { ok = 0; break; }
        p += (size_t)n;
        rem -= (size_t)n;
    }

    close(fd);
    free(data);

    if (!ok) {
        unlink(path);
        return NULL;
    }
    return strdup(path);
}

char *cs_ops_write_text_to_temp_file_alloc(int64_t id, const char *text) {
    if (!text) return NULL;

    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !dir[0]) dir = "/tmp";

    char path[512];
    int needed = snprintf(path, sizeof(path),
                          "%s/clipstar-text-%" PRId64 "-XXXXXX.txt", dir, id);
    if (needed < 0 || (size_t)needed >= sizeof(path))
        return NULL;

    int fd = mkstemps(path, 4);
    if (fd < 0) return NULL;

    const char *p = text;
    size_t rem = strlen(text);
    int ok = 1;
    while (rem > 0) {
        ssize_t n = write(fd, p, rem);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if (n == 0) { ok = 0; break; }
        p += (size_t)n;
        rem -= (size_t)n;
    }

    if (close(fd) < 0) ok = 0;
    if (!ok) {
        unlink(path);
        return NULL;
    }
    return strdup(path);
}

char *cs_ops_read_text_file_alloc(const char *path, size_t max_bytes) {
    if (!path || !path[0]) return NULL;

    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;

    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size < 0 ||
        (uint64_t)st.st_size > (uint64_t)max_bytes) {
        close(fd);
        return NULL;
    }

    size_t cap = (size_t)st.st_size + 1;
    if (cap < 2) cap = 2;
    char *buf = malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }

    size_t used = 0;
    while (used < max_bytes) {
        if (used + 1 >= cap) {
            size_t next_cap = cap * 2;
            if (next_cap > max_bytes + 1) next_cap = max_bytes + 1;
            char *tmp = realloc(buf, next_cap);
            if (!tmp) {
                free(buf);
                close(fd);
                return NULL;
            }
            buf = tmp;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + used, cap - used - 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (n == 0) break;
        used += (size_t)n;
    }

    char extra = 0;
    ssize_t extra_read = 0;
    if (used == max_bytes) {
        do {
            extra_read = read(fd, &extra, 1);
        } while (extra_read < 0 && errno == EINTR);
    }

    close(fd);
    if (extra_read > 0) {
        free(buf);
        return NULL;
    }
    buf[used] = '\0';
    return buf;
}

int cs_ops_spawn_xdg_open(const char *target) {
    if (!target || !target[0]) return -1;

    pid_t pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        int fd = open("/dev/null", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        execlp("xdg-open", "xdg-open", target, (char *)NULL);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

int cs_ops_multi_open_items(CsCore *core, char **items, int count,
                            const int *selected, int cursor,
                            int is_url_list, int *out_opened) {
    if (out_opened) *out_opened = 0;
    if (!core || !items || count <= 0) return 0;

    int selected_count = sel_count_arr(selected, count);
    if (selected_count == 0 && (cursor < 0 || cursor >= count))
        return 0;

    int target_count = selected_count > 0 ? selected_count : 1;
    const char **guard_paths = NULL;
    if (!is_url_list) {
        guard_paths = calloc((size_t)target_count, sizeof(*guard_paths));
        if (!guard_paths) return 0;
    }

    int guard_count = 0;
    for (int i = 0; i < count; i++) {
        int chosen = selected_count > 0 ? selected[i] : (i == cursor);
        if (!chosen) continue;

        if (!items[i] || !items[i][0]) {
            free(guard_paths);
            return 0;
        }
        if (is_url_list) {
            if (!cs_is_valid_url_line(items[i])) {
                free(guard_paths);
                return 0;
            }
        } else {
            if (access(items[i], F_OK) != 0) {
                free(guard_paths);
                return 0;
            }
            guard_paths[guard_count++] = items[i];
        }
    }

    if (guard_count > 0)
        cs_core_set_opened_paths_guard(core, guard_paths, guard_count);
    free(guard_paths);

    int opened = 0;
    int result = 1;
    for (int i = 0; i < count; i++) {
        int chosen = selected_count > 0 ? selected[i] : (i == cursor);
        if (!chosen) continue;

        int rc = cs_ops_spawn_xdg_open(items[i]);
        if (rc == 0) {
            opened++;
            continue;
        }
        result = (rc == 127) ? -2 : -1;
        break;
    }

    if (out_opened) *out_opened = opened;
    return result;
}

void cs_open_plan_free(CsOpenPlan *plan) {
    if (!plan) return;
    for (int i = 0; i < plan->count; i++) {
        if (plan->items[i].is_temp && plan->items[i].remove_temp &&
            plan->items[i].target) {
            unlink(plan->items[i].target);
        }
        free(plan->items[i].target);
    }
    free(plan->items);
    memset(plan, 0, sizeof(*plan));
}

static int cs_open_plan_append(CsOpenPlan *plan, char *target,
                               int is_temp, int is_path) {
    if (!plan || !target || !target[0]) {
        free(target);
        return 0;
    }

    if (plan->count >= plan->capacity) {
        int next_cap = plan->capacity ? plan->capacity * 2 : 16;
        CsOpenTarget *tmp = realloc(plan->items,
                                    (size_t)next_cap * sizeof(*plan->items));
        if (!tmp) {
            if (is_temp) unlink(target);
            free(target);
            return 0;
        }
        plan->items = tmp;
        plan->capacity = next_cap;
    }

    plan->items[plan->count++] = (CsOpenTarget) {
        .target = target,
        .is_temp = is_temp,
        .is_path = is_path,
        .remove_temp = is_temp,
    };
    return 1;
}

int cs_open_plan_add_clip(CsOpenPlan *plan, CsCore *core, const Clip *clip) {
    if (!plan || !core || !clip) return 0;

    if (clip->type == CS_TYPE_TEXT)
        return -1;

    if (clip->type == CS_TYPE_IMAGE) {
        char *path = cs_ops_write_image_to_temp_file_alloc(core, clip->id,
                                                           clip->mime_type);
        return path && cs_open_plan_append(plan, path, 1, 0);
    }

    if (clip->type == CS_TYPE_URL || cs_clip_is_multi_url(clip)) {
        char *text = cs_core_get_text_alloc(core, clip->id);
        int count = 0;
        char **urls = cs_ops_url_list_from_text_alloc(text, &count);
        free(text);
        if (!urls || count <= 0) {
            cs_ops_free_string_list(urls, count);
            return 0;
        }
        int ok = 1;
        for (int i = 0; i < count; i++) {
            char *copy = strdup(urls[i]);
            if (!copy || !cs_open_plan_append(plan, copy, 0, 0)) {
                ok = 0;
                break;
            }
        }
        cs_ops_free_string_list(urls, count);
        return ok;
    }

    if (clip->type == CS_TYPE_FILE || clip->type == CS_TYPE_FOLDER ||
        clip->type == CS_TYPE_MULTI) {
        char *text = cs_core_get_text_alloc(core, clip->id);
        int count = 0;
        char **paths = cs_ops_file_paths_from_payload_alloc(text, &count);
        free(text);
        if (!paths || count <= 0) {
            cs_ops_free_string_list(paths, count);
            return 0;
        }
        int ok = 1;
        for (int i = 0; i < count; i++) {
            if (access(paths[i], F_OK) != 0) {
                ok = 0;
                break;
            }
            char *copy = strdup(paths[i]);
            if (!copy || !cs_open_plan_append(plan, copy, 0, 1)) {
                ok = 0;
                break;
            }
        }
        cs_ops_free_string_list(paths, count);
        return ok;
    }

    return 0;
}

int cs_open_plan_run(CsOpenPlan *plan, CsCore *core,
                     char *status_out, size_t status_sz) {
    set_out_msg(status_out, status_sz, "");
    if (!plan || !core) return 0;

    int path_count = 0;
    for (int i = 0; i < plan->count; i++)
        if (plan->items[i].is_path) path_count++;

    if (path_count > 0) {
        const char **paths = calloc((size_t)path_count, sizeof(*paths));
        if (paths) {
            int pos = 0;
            for (int i = 0; i < plan->count; i++)
                if (plan->items[i].is_path)
                    paths[pos++] = plan->items[i].target;
            cs_core_set_opened_paths_guard(core, paths, path_count);
            free(paths);
        }
    }

    int opened = 0, failed = 0, missing_xdg_open = 0;
    for (int i = 0; i < plan->count; i++) {
        int rc = cs_ops_spawn_xdg_open(plan->items[i].target);
        if (rc == 0) {
            opened++;
            plan->items[i].remove_temp = 0;
            continue;
        }
        failed++;
        if (rc == 127) {
            missing_xdg_open = 1;
            for (int j = i + 1; j < plan->count; j++)
                failed++;
            break;
        }
    }

    if (missing_xdg_open) {
        set_out_msg(status_out, status_sz,
                    "Cannot open selected items: xdg-open is not installed.");
    } else if (opened > 0 && failed == 0) {
        char msg[80];
        snprintf(msg, sizeof(msg), "Opened %d items.", opened);
        set_out_msg(status_out, status_sz, msg);
    } else if (opened > 0) {
        char msg[96];
        snprintf(msg, sizeof(msg),
                 "Opened %d items; %d could not be opened.", opened, failed);
        set_out_msg(status_out, status_sz, msg);
    } else if (failed > 0) {
        set_out_msg(status_out, status_sz, "None of the selected items could be opened.");
    } else {
        set_out_msg(status_out, status_sz, "No openable item was selected.");
    }

    return plan->count > 0 && opened == plan->count && failed == 0;
}
