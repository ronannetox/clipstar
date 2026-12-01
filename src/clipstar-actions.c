/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * clipstar-actions.c - item manipulation, opening, copying and multi-item UI.
 */

#include "clipstar-internal.h"

int check_files_exist(const char *text) {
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

static char *cs_first_file_path_from_payload_alloc(const char *text)
{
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

static int cs_count_file_paths_in_payload(const char *text)
{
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

char **cs_file_paths_from_payload_alloc(const char *text, int *out_count)
{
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

void cs_free_path_list(char **paths, int count)
{
    if (!paths) return;
    for (int i = 0; i < count; i++)
        free(paths[i]);
    free(paths);
}

static int db_clip_is_pinned(int64_t clip_id)
{
    if (!g_db || clip_id < 0) return 0;

    sqlite3_stmt *stmt = NULL;
    int pinned = 0;

    if (sqlite3_prepare_v2(g_db,
        "SELECT starred FROM clips WHERE id = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, clip_id);
        if (sqlite3_step(stmt) == SQLITE_ROW)
            pinned = sqlite3_column_int(stmt, 0) != 0;
        sqlite3_finalize(stmt);
    }

    return pinned;
}

static int cs_trimmed_text_equals(const char *left, const char *right)
{
    if (!left || !right) return 0;

    const char *left_start = left;
    const char *right_start = right;

    while (*left_start == ' ' || *left_start == '\t' ||
           *left_start == '\r' || *left_start == '\n')
        left_start++;

    while (*right_start == ' ' || *right_start == '\t' ||
           *right_start == '\r' || *right_start == '\n')
        right_start++;

    const char *left_end = left_start + strlen(left_start);
    const char *right_end = right_start + strlen(right_start);

    while (left_end > left_start &&
           (left_end[-1] == ' ' || left_end[-1] == '\t' ||
            left_end[-1] == '\r' || left_end[-1] == '\n'))
        left_end--;

    while (right_end > right_start &&
           (right_end[-1] == ' ' || right_end[-1] == '\t' ||
            right_end[-1] == '\r' || right_end[-1] == '\n'))
        right_end--;

    size_t left_len = (size_t)(left_end - left_start);
    size_t right_len = (size_t)(right_end - right_start);

    return left_len == right_len &&
           memcmp(left_start, right_start, left_len) == 0;
}

/*
 * A MULTI entry has no clip id of its own, so protect it by matching its
 * normalized content against pinned single-item clips. Pinned MULTI clips are
 * handled separately by db_clip_is_pinned(), which prevents editing the whole
 * container.
 */
static int db_multi_entry_is_pinned(const char *item, int is_url_list)
{
    if (!g_db || !item || !item[0]) return 0;

    sqlite3_stmt *stmt = NULL;
    const char *sql = is_url_list
        ? "SELECT text FROM clips WHERE starred = 1 AND type = ?;"
        : "SELECT text FROM clips WHERE starred = 1 AND type IN (?, ?);";

    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK)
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
            char *path = cs_first_file_path_from_payload_alloc(text);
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

static int multi_selection_contains_pinned_entry(char **items, int count,
                                                 const int *selected,
                                                 int is_url_list)
{
    if (!items || !selected || count <= 0) return 0;

    for (int i = 0; i < count; i++) {
        if (selected[i] && db_multi_entry_is_pinned(items[i], is_url_list))
            return 1;
    }

    return 0;
}

static int cs_spawn_xdg_open(const char *target);

int cs_path_type_from_path(const char *path)
{
    struct stat st;
    if (path && stat(path, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return CS_TYPE_FOLDER;
        return CS_TYPE_FILE;
    }
    return -1;
}

static const char *cs_basename_or_path(const char *path)
{
    if (!path || !path[0]) return "(empty)";
    const char *slash = strrchr(path, '/');
    if (slash && slash[1]) return slash + 1;
    return path;
}

static char *cs_join_paths_for_payload_alloc(char **paths, int count)
{
    if (!paths || count <= 0) return NULL;

    size_t cap = 256;
    size_t pos = 0;
    char *raw = malloc(cap);
    if (!raw) return NULL;
    raw[0] = '\0';

    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        size_t len = strlen(paths[i]);
        if (pos + len + 2 > cap) {
            cap = (pos + len + 2) * 2;
            char *tmp = realloc(raw, cap);
            if (!tmp) { free(raw); return NULL; }
            raw = tmp;
        }
        memcpy(raw + pos, paths[i], len);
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

static char *cs_file_preview_from_paths_alloc(char **paths, int count)
{
    if (!paths || count <= 0) return strdup("(empty)");

    const char *base = cs_basename_or_path(paths[0]);
    char buf[256];
    if (count > 1)
        snprintf(buf, sizeof(buf), "%s (+%d)", base, count - 1);
    else
        snprintf(buf, sizeof(buf), "%s", base);

    return strdup(buf);
}

static int db_update_file_clip_paths(int64_t clip_id, char **paths, int count)
{
    if (clip_id < 0) return 0;

    if (count <= 0) {
        return db_delete(clip_id);
    }

    char *raw = cs_join_paths_for_payload_alloc(paths, count);
    if (!raw) return 0;

    size_t payload_len = 0;
    char *payload = build_gnome_file_payload(raw, &payload_len);
    free(raw);
    if (!payload || payload_len == 0) {
        free(payload);
        return 0;
    }

    int type = CS_TYPE_MULTI;
    if (count == 1) {
        int path_type = cs_path_type_from_path(paths[0]);
        type = (path_type == CS_TYPE_FOLDER) ? CS_TYPE_FOLDER : CS_TYPE_FILE;
    }

    char *preview = cs_file_preview_from_paths_alloc(paths, count);
    if (!preview) {
        free(payload);
        return 0;
    }

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "UPDATE clips SET type = ?, text = ?, blob = NULL, "
        "mime_type = ?, preview = ? "
        "WHERE id = ?;";

    int ok = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, type);
        sqlite3_bind_text(stmt, 2, payload, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, "x-special/gnome-copied-files", -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 4, preview, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 5, clip_id);
        sqlite3_step(stmt);
        ok = sqlite3_changes(g_db) > 0;
        sqlite3_finalize(stmt);
    }

    free(preview);
    free(payload);

    if (ok) fts_sync();
    return ok;
}

static char *cs_url_preview_from_items_alloc(char **urls, int count)
{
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

static int db_update_url_clip_items(int64_t clip_id, char **urls, int count)
{
    if (clip_id < 0) return 0;

    if (count <= 0)
        return db_delete(clip_id);

    char *text = cs_join_paths_for_payload_alloc(urls, count);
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
        "mime_type = ?, preview = ? "
        "WHERE id = ?;";

    int ok = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, type);
        sqlite3_bind_text(stmt, 2, text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, mime_type, -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 4, preview, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 5, clip_id);
        sqlite3_step(stmt);
        ok = sqlite3_changes(g_db) > 0;
        sqlite3_finalize(stmt);
    }

    free(preview);
    free(text);

    if (ok) fts_sync();
    return ok;
}

static void cs_remove_path_from_list(char **paths, int *count, int idx)
{
    if (!paths || !count || idx < 0 || idx >= *count) return;

    free(paths[idx]);
    for (int i = idx; i + 1 < *count; i++)
        paths[i] = paths[i + 1];
    paths[*count - 1] = NULL;
    (*count)--;
}

static int confirm_delete_multi_path(int index, const char *path,
                                     CsDialogResizeHandler resize_handler,
                                     void *resize_userdata)
{
    char line1[64];
    char line2[CS_PREVIEW_LEN + 32];

    snprintf(line1, sizeof(line1), "Delete item #%d?", index + 1);

    const char *content = path;
    if (!content || !content[0])
        content = "[empty]";

    snprintf(line2, sizeof(line2), "Content: %s", content);

    return dialog_confirm_embedded("Confirm deletion", line1, line2, 0,
                                   resize_handler, resize_userdata);
}

static int multi_sel_count(const int *selected, int count)
{
    int n = 0;
    if (!selected || count <= 0) return 0;
    for (int i = 0; i < count; i++)
        if (selected[i]) n++;
    return n;
}

static void multi_sel_clear(int *selected, int count, SelMode *mode,
                            int *anchor, int *pivot)
{
    if (selected && count > 0)
        memset(selected, 0, (size_t)count * sizeof(int));
    if (mode) *mode = SEL_NONE;
    if (anchor) *anchor = 0;
    if (pivot) *pivot = 0;
}

static void multi_sel_range_extend(int *selected, int count, int anchor, int pivot,
                                   SelMode *mode)
{
    if (!selected || count <= 0) return;
    if (anchor < 0) anchor = 0;
    if (anchor >= count) anchor = count - 1;
    if (pivot < 0) pivot = 0;
    if (pivot >= count) pivot = count - 1;

    memset(selected, 0, (size_t)count * sizeof(int));

    int lo = anchor < pivot ? anchor : pivot;
    int hi = anchor < pivot ? pivot  : anchor;
    for (int i = lo; i <= hi; i++)
        selected[i] = 1;

    if (mode) *mode = SEL_RANGE;
}

static void multi_sel_toggle(int *selected, int count, int idx,
                             SelMode *mode, int *anchor, int *pivot)
{
    if (!selected || idx < 0 || idx >= count) return;

    selected[idx] = !selected[idx];

    if (multi_sel_count(selected, count) > 0) {
        if (mode) *mode = SEL_MANUAL;
        if (anchor) *anchor = idx;
        if (pivot) *pivot = idx;
    } else {
        multi_sel_clear(selected, count, mode, anchor, pivot);
    }
}

static void multi_sel_remove_index(int *selected, int *count, int idx,
                                   SelMode *mode, int *anchor, int *pivot)
{
    if (!selected || !count || idx < 0 || idx >= *count) return;

    for (int i = idx; i + 1 < *count; i++)
        selected[i] = selected[i + 1];
    selected[*count - 1] = 0;

    if (anchor && *anchor >= *count - 1) *anchor = *count - 2;
    if (pivot  && *pivot  >= *count - 1) *pivot  = *count - 2;
    if (anchor && *anchor < 0) *anchor = 0;
    if (pivot  && *pivot  < 0) *pivot  = 0;

    if (multi_sel_count(selected, *count - 1) == 0)
        multi_sel_clear(selected, *count - 1, mode, anchor, pivot);
    else if (mode && *mode == SEL_RANGE)
        *mode = SEL_MANUAL;
}

/*
 * Open the focused MULTI entry or every selected entry.
 *
 * The validation pass happens before the first xdg-open call. This keeps a
 * selection intact and prevents partial opening when one of its paths is
 * already missing or one URL is malformed. A runtime xdg-open failure cannot
 * be rolled back, but is still reported as a failed batch and the selection
 * remains available for retry.
 *
 * Return values:
 *   1  every requested item was opened
 *   0  validation/preparation failed before opening anything
 *  -1  xdg-open failed for at least one item
 *  -2  xdg-open is not installed
 */
static int multi_open_items(char **items, int count, const int *selected,
                            int cursor, int is_url_list,
                            int *out_opened)
{
    if (out_opened) *out_opened = 0;
    if (!items || count <= 0) return 0;

    int selected_count = multi_sel_count(selected, count);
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
        int chosen = selected_count > 0 ? selected[i] : i == cursor;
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
        db_set_opened_paths_guard(guard_paths, guard_count);
    free(guard_paths);

    int opened = 0;
    int failed = 0;
    int result = 1;

    for (int i = 0; i < count; i++) {
        int chosen = selected_count > 0 ? selected[i] : i == cursor;
        if (!chosen) continue;

        int rc = cs_spawn_xdg_open(items[i]);
        if (rc == 0) {
            opened++;
            continue;
        }

        failed++;
        result = (rc == 127) ? -2 : -1;
        break;
    }

    if (out_opened) *out_opened = opened;
    return result;
}

static int copy_path_array_to_clipboard(char **paths, int count);

static int multi_copy_paths_to_clipboard(char **paths, int count,
                                         const int *selected, int cursor,
                                         int *out_copied_count,
                                         int *out_missing_count)
{
    if (out_copied_count) *out_copied_count = 0;
    if (out_missing_count) *out_missing_count = 0;
    if (!paths || count <= 0) return 0;

    int selected_count = multi_sel_count(selected, count);
    int target_count = selected_count > 0 ? selected_count : 1;

    if (selected_count == 0 && (cursor < 0 || cursor >= count))
        return 0;

    char **copy_paths = calloc((size_t)target_count, sizeof(char *));
    if (!copy_paths) return 0;

    int pos = 0;
    int missing = 0;

    if (selected_count > 0) {
        for (int i = 0; i < count; i++) {
            if (!selected[i]) continue;

            if (cs_path_type_from_path(paths[i]) < 0) {
                missing++;
                continue;
            }

            copy_paths[pos++] = paths[i];
        }
    } else {
        if (cs_path_type_from_path(paths[cursor]) < 0)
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

    if (ok && out_copied_count)
        *out_copied_count = pos;

    return ok;
}

static int copy_url_array_to_clipboard(char **urls, int count)
{
    if (!urls || count <= 0) return 0;

    char *text = cs_join_paths_for_payload_alloc(urls, count);
    if (!text) return 0;

    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    if (count > 1)
        db_set_multi_url_guard(text);
    else
        db_clear_multi_url_guard();

    int ok = clipboard_pipe(text, (int)strlen(text),
                            "text/plain;charset=utf-8",
                            wayland_display, x_display);

    if (!ok)
        db_clear_multi_url_guard();

    free(text);
    return ok;
}

static int multi_copy_urls_to_clipboard(char **urls, int count,
                                        const int *selected, int cursor,
                                        int *out_copied_count)
{
    if (out_copied_count) *out_copied_count = 0;
    if (!urls || count <= 0) return 0;

    int selected_count = multi_sel_count(selected, count);
    int target_count = selected_count > 0 ? selected_count : 1;

    if (selected_count == 0 && (cursor < 0 || cursor >= count))
        return 0;

    char **copy_urls = calloc((size_t)target_count, sizeof(char *));
    if (!copy_urls) return 0;

    int pos = 0;
    if (selected_count > 0) {
        for (int i = 0; i < count; i++) {
            if (selected[i])
                copy_urls[pos++] = urls[i];
        }
    } else {
        copy_urls[pos++] = urls[cursor];
    }

    int ok = copy_url_array_to_clipboard(copy_urls, pos);
    free(copy_urls);

    if (ok && out_copied_count)
        *out_copied_count = pos;

    return ok;
}

static int multi_paths_count_valid(char **paths, int count)
{
    int valid = 0;
    if (!paths || count <= 0) return 0;

    for (int i = 0; i < count; i++) {
        if (cs_path_type_from_path(paths[i]) >= 0)
            valid++;
    }

    return valid;
}

static int multi_paths_count_missing(char **paths, int count)
{
    int missing = 0;
    if (!paths || count <= 0) return 0;

    for (int i = 0; i < count; i++) {
        if (cs_path_type_from_path(paths[i]) < 0)
            missing++;
    }

    return missing;
}

static int multi_paths_all_missing(char **paths, int count)
{
    return count > 0 && multi_paths_count_valid(paths, count) == 0;
}

static int copy_path_array_to_clipboard(char **paths, int count)
{
    if (!paths || count <= 0) return 0;

    char *raw = cs_join_paths_for_payload_alloc(paths, count);
    if (!raw) return 0;

    size_t payload_len = 0;
    char *payload = build_gnome_file_payload(raw, &payload_len);
    free(raw);
    if (!payload || payload_len == 0) {
        free(payload);
        return 0;
    }

    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    int ok = clipboard_pipe(payload, (int)payload_len,
                            "x-special/gnome-copied-files",
                            wayland_display, x_display);

    if (!ok) {
        const char *uri_start = strchr(payload, '\n');
        if (uri_start && uri_start[1]) {
            uri_start++;
            size_t uri_len = payload_len - (size_t)(uri_start - payload);
            ok = clipboard_pipe(uri_start, (int)uri_len,
                                "text/uri-list",
                                wayland_display, x_display);
        }
    }

    free(payload);
    return ok;
}

static int copy_multi_clip_valid_paths(int64_t clip_id, int *out_valid, int *out_missing)
{
    if (out_valid) *out_valid = 0;
    if (out_missing) *out_missing = 0;

    char *text = db_get_text(clip_id);
    if (!text) return 0;

    int count = 0;
    char **paths = cs_file_paths_from_payload_alloc(text, &count);
    free(text);

    if (!paths || count <= 0) {
        cs_free_path_list(paths, count);
        return 0;
    }

    char **valid_paths = calloc((size_t)count, sizeof(char *));
    if (!valid_paths) {
        cs_free_path_list(paths, count);
        return 0;
    }

    int valid = 0;
    int missing = 0;
    for (int i = 0; i < count; i++) {
        if (cs_path_type_from_path(paths[i]) < 0)
            missing++;
        else
            valid_paths[valid++] = paths[i];
    }

    int ok = (valid > 0) ? copy_path_array_to_clipboard(valid_paths, valid) : 0;

    free(valid_paths);
    cs_free_path_list(paths, count);

    if (out_valid) *out_valid = valid;
    if (out_missing) *out_missing = missing;
    return ok;
}

static void draw_multi_preview_bar(WINDOW *dlg, int row, int cols,
                                   int64_t clip_id, int type,
                                   const char *mime_type,
                                   char **items, int count,
                                   int is_url_list)
{
    if (!dlg || row < 0 || cols <= 0) return;

    wattron(dlg, COLOR_PAIR(CP_BORDER));
    if (cols > 2)
        mvwhline(dlg, row, 1, ACS_HLINE, cols - 2);
    wattroff(dlg, COLOR_PAIR(CP_BORDER));

    const char *label = (!is_url_list && multi_paths_all_missing(items, count))
        ? "MISSING"
        : type_label(type >= 0 ? type : CS_TYPE_MULTI);

    char preview[256];
    snprintf(preview, sizeof(preview), " ID:%" PRId64 " | %s | %s ",
             clip_id, label,
             (mime_type && mime_type[0]) ? mime_type : "—");

    wattron(dlg, COLOR_PAIR(CP_DIM));
    if (cols > 4) {
        int max_preview = cols - 4;
        int preview_len = (int)strlen(preview);
        if (preview_len > max_preview) {
            char saved = preview[max_preview];
            preview[max_preview] = '\0';
            mvwprintw(dlg, row, 2, "%s", preview);
            preview[max_preview] = saved;
        } else {
            mvwprintw(dlg, row, 2, "%s", preview);
        }
    }
    wattroff(dlg, COLOR_PAIR(CP_DIM));
}

static int confirm_delete_multi_selection(int selected_count,
                                          CsDialogResizeHandler resize_handler,
                                          void *resize_userdata)
{
    char line1[64];

    snprintf(line1, sizeof(line1), "Delete %d selected items?", selected_count);

    return dialog_confirm_embedded("Confirm Multiple Deletion", line1,
                                   "This action cannot be undone!", 0,
                                   resize_handler, resize_userdata);
}

static int multi_dialog_compute_geometry(int *out_h, int *out_w, int *out_y, int *out_x, int *out_list_rows)
{
    int dlg_h = LINES - 4;
    if (dlg_h > 18) dlg_h = 18;
    if (dlg_h < 8) dlg_h = LINES > 2 ? LINES - 2 : LINES;

    int dlg_w = COLS - 8;
    if (dlg_w > 104) dlg_w = 104;
    if (dlg_w < 40) dlg_w = COLS > 2 ? COLS - 2 : COLS;
    if (dlg_h < 6 || dlg_w < 24) return 0;

    int dy = (LINES - dlg_h) / 2;
    int dx = (COLS  - dlg_w) / 2;
    if (dy < 0) dy = 0;
    if (dx < 0) dx = 0;

    if (out_h) *out_h = dlg_h;
    if (out_w) *out_w = dlg_w;
    if (out_y) *out_y = dy;
    if (out_x) *out_x = dx;
    if (out_list_rows) {
        int rows = dlg_h - 4;
        *out_list_rows = rows > 1 ? rows : 1;
    }

    return 1;
}

static int multi_dialog_rebuild_window(WINDOW **dlg,
                                       int *dlg_h, int *dlg_w,
                                       int *dy, int *dx,
                                       int *list_rows)
{
    int new_h = 0, new_w = 0, new_y = 0, new_x = 0, new_rows = 0;

    if (!multi_dialog_compute_geometry(&new_h, &new_w, &new_y, &new_x,
                                       &new_rows))
        return 0;

    /* Geometry changes invalidate the complete visual layout of MULTI.
       Never copy cells from the old WINDOW into the new one: that also copies
       borders, footer rows and list positions calculated for the previous
       dimensions, leaving ghost borders or stale rows after a shrink/grow.
       Keep only logical state (cursor/offset/selection) in the caller and let
       the next render rebuild every cell from that state. */
    WINDOW *old = *dlg;
    WINDOW *fresh = newwin(new_h, new_w, new_y, new_x);
    if (!fresh) return 0;

    werase(fresh);
    if (old)
        delwin(old);

    *dlg = fresh;

    *dlg_h = new_h;
    *dlg_w = new_w;
    *dy = new_y;
    *dx = new_x;
    *list_rows = new_rows;

    keypad(*dlg, TRUE);
    wtimeout(*dlg, CS_REFRESH_MS);
    clearok(*dlg, TRUE);
    touchwin(*dlg);
    return 1;
}

static int multi_dialog_resize_window(WINDOW **dlg, int *dlg_h, int *dlg_w,
                                      int *dy, int *dx, int *list_rows)
{
    /* Queue the base layer only. The MULTI loop redraws the new window and
       commits both layers together, avoiding an intermediate damaged frame. */
    clearok(stdscr, TRUE);
    touchwin(stdscr);
    redraw_deferred(stdscr);

    return multi_dialog_rebuild_window(dlg, dlg_h, dlg_w,
                                       dy, dx, list_rows);
}

static int multi_dialog_resize_window_deferred(WINDOW **dlg,
                                               int *dlg_h, int *dlg_w,
                                               int *dy, int *dx,
                                               int *list_rows)
{
    clearok(stdscr, TRUE);
    touchwin(stdscr);
    redraw_deferred(stdscr);

    return multi_dialog_rebuild_window(dlg, dlg_h, dlg_w,
                                       dy, dx, list_rows);
}

typedef struct {
    WINDOW **dlg;
    int *dlg_h;
    int *dlg_w;
    int *dy;
    int *dx;
    int *list_rows;

    /* Logical state required to repaint the owner while a child modal owns
       the input loop.  A resize must rebuild every layer of the modal stack,
       not merely allocate a new WINDOW for the layer underneath. */
    const char *title;
    int64_t clip_id;
    char **items;
    int *count;
    int is_url_list;
    int *selected_items;
    int *cursor;
    int *offset;
    int dialog_clip_type;
    const char *dialog_mime_type;
} CsMultiDialogResizeContext;

static void multi_dialog_draw_owner_for_modal(CsMultiDialogResizeContext *ctx)
{
    if (!ctx || !ctx->dlg || !*ctx->dlg || !ctx->dlg_h || !ctx->dlg_w ||
        !ctx->list_rows || !ctx->count || !ctx->cursor || !ctx->offset)
        return;

    WINDOW *dlg = *ctx->dlg;
    int dlg_h = *ctx->dlg_h;
    int dlg_w = *ctx->dlg_w;
    int list_rows = *ctx->list_rows;
    int count = *ctx->count;
    int cursor = *ctx->cursor;
    int offset = *ctx->offset;

    if (count > 0) {
        if (cursor < 0) cursor = 0;
        if (cursor >= count) cursor = count - 1;

        int max_offset = count - list_rows;
        if (max_offset < 0) max_offset = 0;
        if (offset < 0) offset = 0;
        if (cursor < offset) offset = cursor;
        if (cursor >= offset + list_rows)
            offset = cursor - list_rows + 1;
        if (offset > max_offset) offset = max_offset;
        if (offset < 0) offset = 0;
    } else {
        cursor = 0;
        offset = 0;
    }

    *ctx->cursor = cursor;
    *ctx->offset = offset;

    werase(dlg);

    wattron(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);
    box(dlg, 0, 0);
    char title_buf[128];
    snprintf(title_buf, sizeof(title_buf), " %s ",
             ctx->title ? ctx->title : "Clipboard items");
    mvwaddstr_trunc(dlg, 0, 2, title_buf, dlg_w - 4);
    wattroff(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);

    for (int i = 0; i < list_rows; i++) {
        int idx = offset + i;
        int y = 1 + i;
        int row_focused = (idx == cursor);

        if (row_focused)
            wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else
            wattron(dlg, COLOR_PAIR(CP_NORMAL));

        mvwhline(dlg, y, 1, ' ', dlg_w - 2);

        if (idx < count && ctx->items) {
            int marked = ctx->selected_items && ctx->selected_items[idx] != 0;
            int ptype = ctx->is_url_list
                ? CS_TYPE_URL : cs_path_type_from_path(ctx->items[idx]);
            int kind_color = ctx->is_url_list              ? CP_TYPE_URL :
                             (ptype == CS_TYPE_FOLDER) ? CP_TYPE_FOLDER :
                             (ptype == CS_TYPE_FILE)   ? CP_TYPE_FILE : CP_ERROR;
            const char *kind = ctx->is_url_list              ? "URL" :
                               (ptype == CS_TYPE_FOLDER) ? "FOLDER" :
                               (ptype == CS_TYPE_FILE)   ? "FILE" : "MISSING";

            mvwprintw(dlg, y, 3, "%c%3d", marked ? '*' : ' ', idx + 1);

            if (row_focused)
                wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
            else
                wattroff(dlg, COLOR_PAIR(CP_NORMAL));

            wattron(dlg, COLOR_PAIR(kind_color) | (row_focused ? A_BOLD : 0));
            mvwprintw(dlg, y, 8, " %-6s ", kind);
            wattroff(dlg, COLOR_PAIR(kind_color) | A_BOLD);

            if (row_focused)
                wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
            else
                wattron(dlg, COLOR_PAIR(CP_NORMAL));

            mvwaddstr_trunc(dlg, y, 17, ctx->items[idx], dlg_w - 19);
        }

        if (row_focused)
            wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else
            wattroff(dlg, COLOR_PAIR(CP_NORMAL));
    }

    draw_multi_preview_bar(dlg, dlg_h - 3, dlg_w, ctx->clip_id,
                           ctx->dialog_clip_type, ctx->dialog_mime_type,
                           ctx->items, count, ctx->is_url_list);

    wattron(dlg, COLOR_PAIR(CP_STATUS));
    if (dlg_w > 2)
        mvwhline(dlg, dlg_h - 2, 1, ' ', dlg_w - 2);

    int selected_count = ctx->selected_items
        ? multi_sel_count(ctx->selected_items, count) : 0;
    int right_width = 0;
    if (selected_count > 0)
        right_width = draw_selection_count_right(dlg, dlg_h - 2,
                                                  dlg_w - 1,
                                                  selected_count);
    else if (count > 0)
        right_width = draw_position_right(dlg, dlg_h - 2, dlg_w - 1,
                                          cursor, count);

    int shortcut_width = dlg_w - 4 - right_width;
    if (right_width > 0 && shortcut_width > 0) shortcut_width--;
    if (shortcut_width < 0) shortcut_width = 0;

    /* draw_*_right() temporarily installs its own color pair. ncurses color
       pairs are not stacked, so explicitly restore the MULTI footer pair
       before painting the navigation shortcuts after a modal resize. */
    wattron(dlg, COLOR_PAIR(CP_STATUS));
    mvwaddstr_trunc(dlg, dlg_h - 2, 2,
                    multi_footer_shortcuts(ctx->is_url_list),
                    shortcut_width);
    wattroff(dlg, COLOR_PAIR(CP_STATUS));

    /* Queue, but do not physically present, the rebuilt owner. The child
       confirmation's next wrefresh() commits stdscr + MULTI + confirmation
       together, so the user never sees an empty intermediate MULTI window. */
    touchwin(dlg);
    wnoutrefresh(dlg);
}

static int multi_dialog_child_resize(void *userdata)
{
    CsMultiDialogResizeContext *ctx = userdata;
    if (!ctx || !ctx->dlg || !ctx->dlg_h || !ctx->dlg_w ||
        !ctx->dy || !ctx->dx || !ctx->list_rows)
        return 0;

    if (!multi_dialog_resize_window_deferred(ctx->dlg,
                                             ctx->dlg_h, ctx->dlg_w,
                                             ctx->dy, ctx->dx,
                                             ctx->list_rows))
        return 0;

    /* The child modal currently owns the input loop, so the normal MULTI loop
       cannot repaint this new WINDOW until the child closes. Repaint the owner
       here from logical state and queue it underneath the confirmation. */
    multi_dialog_draw_owner_for_modal(ctx);
    return 1;
}

static int dialog_show_multi_list(const char *title, int64_t clip_id,
                                  char **items, int count, int is_url_list)
{
    if (!items || count <= 0) return 0;

    int previous_main_cursor_visible = g_main_cursor_visible;
    int saved_main_cursor = g_cursor;
    int saved_main_offset = g_offset;
    int clip_was_active = (clip_id >= 0 && clip_id == g_newest_clip_id);

    int dlg_h = 0;
    int dlg_w = 0;
    int dy = 0;
    int dx = 0;
    int list_rows = 0;

    if (!multi_dialog_compute_geometry(&dlg_h, &dlg_w, &dy, &dx, &list_rows))
        return 0;

    WINDOW *dlg = newwin(dlg_h, dlg_w, dy, dx);
    if (!dlg) return 0;

    CsMultiDialogResizeContext resize_context = {0};

    g_main_cursor_visible = 0;
    redraw(stdscr);

    keypad(dlg, TRUE);
    wtimeout(dlg, CS_REFRESH_MS);

    int list_y = 1;
    int cursor = 0;
    int offset = 0;
    int done = 0;
    int changed = 0;
    int copied_to_new_entry = 0;
    char local_status[CS_SHARE_MESSAGE_LEN] = {0};
    int64_t local_status_time = 0;
    int dialog_clip_type = db_get_type(clip_id);
    char *dialog_mime_type = db_get_mime_type_alloc(clip_id);

    int *selected_items = calloc((size_t)count, sizeof(int));
    if (!selected_items) {
        free(dialog_mime_type);
        delwin(dlg);
        g_cursor = saved_main_cursor;
        g_offset = saved_main_offset;
        g_main_cursor_visible = previous_main_cursor_visible;
        redraw(stdscr);
        return 0;
    }

    SelMode sel_mode = SEL_NONE;
    int sel_anchor = 0;
    int sel_pivot = 0;
    int64_t last_click_time = 0;
    int last_click_index = -1;
    int expiry_cursor = -1;
    int64_t expiry_lookup_time = 0;
    int64_t cursor_expires_at = 0;
    int detail_count_snapshot = count;
    CsDetailDebounce detail_cursor = { -1, -1, 0 };
    detail_debounce_reset(&detail_cursor, cursor);
    CsMarqueeState footer_marquee = {0};
    int multi_cursor_visible = 1;
    int help_pending = 0;
    int help_offset = 0;
    int help_reopen_deferred = 0;
    marquee_reset(&footer_marquee);

    resize_context.dlg = &dlg;
    resize_context.dlg_h = &dlg_h;
    resize_context.dlg_w = &dlg_w;
    resize_context.dy = &dy;
    resize_context.dx = &dx;
    resize_context.list_rows = &list_rows;
    resize_context.title = title;
    resize_context.clip_id = clip_id;
    resize_context.items = items;
    resize_context.count = &count;
    resize_context.is_url_list = is_url_list;
    resize_context.selected_items = selected_items;
    resize_context.cursor = &cursor;
    resize_context.offset = &offset;
    resize_context.dialog_clip_type = dialog_clip_type;
    resize_context.dialog_mime_type = dialog_mime_type;

#define MULTI_PAGE_SIZE() (list_rows > 1 ? list_rows : 1)
#define MULTI_SELECTED_COUNT() multi_sel_count(selected_items, count)
#define MULTI_CLEAR_SELECTION() multi_sel_clear(selected_items, count, &sel_mode, &sel_anchor, &sel_pivot)
#define MULTI_SET_STATUS(...) do {                                            \
        snprintf(local_status, sizeof(local_status), __VA_ARGS__);            \
        local_status_time = monotonic_ms();                                   \
        marquee_note_activity(&footer_marquee);                               \
    } while (0)
#define MULTI_CLEAR_STATUS() do {                                             \
        local_status[0] = '\0';                                               \
        local_status_time = 0;                                                \
    } while (0)
#define MULTI_EXTEND_RANGE(target_) do {                                      \
        if (count > 0) {                                                       \
            int _target = (target_);                                           \
            if (_target < 0) _target = 0;                                      \
            if (_target >= count) _target = count - 1;                         \
            int _anchor = (sel_mode == SEL_RANGE) ? sel_anchor : cursor;       \
            cursor = _target;                                                  \
            sel_anchor = _anchor;                                              \
            sel_pivot = cursor;                                                \
            multi_sel_range_extend(selected_items, count, sel_anchor,          \
                                   sel_pivot, &sel_mode);                      \
        }                                                                      \
    } while (0)


    if (!is_url_list) {
        int initial_valid_count = multi_paths_count_valid(items, count);
        int initial_missing_count = multi_paths_count_missing(items, count);
        if (initial_missing_count > 0 && initial_valid_count > 0) {
            MULTI_SET_STATUS("This MULTI item has missing items.");
        } else if (initial_missing_count > 0 && initial_valid_count == 0) {
            MULTI_SET_STATUS("Cannot copy: all items no longer exist.");
        }
    }

    while (!done) {
        if (count <= 0) break;
        if (cursor < 0) cursor = 0;
        if (cursor >= count) cursor = count - 1;
        if (offset < 0) offset = 0;
        int max_offset = count - list_rows;
        if (max_offset < 0) max_offset = 0;

        if (cursor < offset) offset = cursor;
        if (cursor >= offset + list_rows) offset = cursor - list_rows + 1;

        /* Same viewport correction used by the main list: if the MULTI dialog
           grows, pull the first visible row up instead of leaving blank rows. */
        if (offset > max_offset) offset = max_offset;
        if (offset < 0) offset = 0;

        werase(dlg);

        wattron(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);
        box(dlg, 0, 0);
        char title_buf[128];
        snprintf(title_buf, sizeof(title_buf), " %s ", title ? title : "Clipboard items");
        mvwaddstr_trunc(dlg, 0, 2, title_buf, dlg_w - 4);
        wattroff(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);

        int selected_count = MULTI_SELECTED_COUNT();

        for (int i = 0; i < list_rows; i++) {
            int idx = offset + i;
            int y = list_y + i;
            int row_focused = multi_cursor_visible && (idx == cursor);

            if (row_focused)
                wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
            else
                wattron(dlg, COLOR_PAIR(CP_NORMAL));

            mvwhline(dlg, y, 1, ' ', dlg_w - 2);

            if (idx < count) {
                int marked = selected_items[idx] != 0;
                int ptype = is_url_list ? CS_TYPE_URL : cs_path_type_from_path(items[idx]);
                int kind_color = is_url_list              ? CP_TYPE_URL :
                                 (ptype == CS_TYPE_FOLDER) ? CP_TYPE_FOLDER :
                                 (ptype == CS_TYPE_FILE)   ? CP_TYPE_FILE : CP_ERROR;
                const char *kind = is_url_list              ? "URL" :
                                   (ptype == CS_TYPE_FOLDER) ? "FOLDER" :
                                   (ptype == CS_TYPE_FILE)   ? "FILE" : "MISSING";

                mvwprintw(dlg, y, 3, "%c%3d", marked ? '*' : ' ', idx + 1);

                if (row_focused)
                    wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
                else
                    wattroff(dlg, COLOR_PAIR(CP_NORMAL));

                wattron(dlg, COLOR_PAIR(kind_color) | (row_focused ? A_BOLD : 0));
                mvwprintw(dlg, y, 8, " %-6s ", kind);
                wattroff(dlg, COLOR_PAIR(kind_color) | A_BOLD);

                if (row_focused)
                    wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
                else
                    wattron(dlg, COLOR_PAIR(CP_NORMAL));

                mvwaddstr_trunc(dlg, y, 17, items[idx], dlg_w - 19);
            }

            if (row_focused)
                wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
            else
                wattroff(dlg, COLOR_PAIR(CP_NORMAL));
        }

        draw_multi_preview_bar(dlg, dlg_h - 3, dlg_w, clip_id,
                               dialog_clip_type, dialog_mime_type,
                               items, count, is_url_list);

        int64_t now_ms = monotonic_ms();
        int local_status_visible = local_status[0] &&
                                   now_ms < local_status_time + 3000;
        if (local_status[0] && !local_status_visible)
            MULTI_CLEAR_STATUS();

        if (detail_count_snapshot != count) {
            detail_count_snapshot = count;
            detail_debounce_reset(&detail_cursor, cursor);
            expiry_cursor = -1;
            cursor_expires_at = 0;
        }

        int detail_cursor_index = (int)detail_debounce_update(
            &detail_cursor, cursor, now_ms);
        int detail_stabilizing = detail_cursor.displayed_value != cursor;

        /* As soon as MULTI navigation begins, hide the expiry belonging to
           the previous URL. Query and display the new URL only after the
           cursor has remained stable for CS_DETAIL_STABILIZE_MS. */
        if (detail_stabilizing) {
            cursor_expires_at = 0;
            expiry_cursor = -1;
            expiry_lookup_time = now_ms;
        } else if (is_url_list && detail_cursor_index >= 0 &&
                   detail_cursor_index < count &&
                   (detail_cursor_index != expiry_cursor ||
                    now_ms >= expiry_lookup_time + 1000)) {
            cursor_expires_at = db_get_generated_url_expires_at(
                items[detail_cursor_index]);
            expiry_cursor = detail_cursor_index;
            expiry_lookup_time = now_ms;
        } else if (!is_url_list || detail_cursor_index < 0 ||
                   detail_cursor_index >= count) {
            cursor_expires_at = 0;
            expiry_cursor = -1;
            expiry_lookup_time = now_ms;
        }

        /* Keep the complete MULTI footer light gray. Temporary messages and
           expiry text paint only the cells occupied by their own text black. */
        wattron(dlg, COLOR_PAIR(CP_STATUS));
        if (dlg_w > 2)
            mvwhline(dlg, dlg_h - 2, 1, ' ', dlg_w - 2);
        wattroff(dlg, COLOR_PAIR(CP_STATUS));

        int right_width = 0;
        if (local_status_visible) {
            marquee_note_activity(&footer_marquee);
            int footer_available = dlg_w > 3 ? dlg_w - 3 : 0;
            right_width = draw_message_right(
                dlg, dlg_h - 2, dlg_w - 1,
                footer_message_max_width(footer_available), local_status);
        } else if (selected_count > 0) {
            /* As in the main footer, selection feedback takes priority over
               generated-link expiry so only one right-side indicator is
               shown while a MULTI selection is active. */
            right_width = draw_selection_count_right(dlg, dlg_h - 2,
                                                      dlg_w - 1,
                                                      selected_count);
        } else if (is_url_list && cursor_expires_at > 0) {
            right_width = draw_expiry_right(dlg, dlg_h - 2, dlg_w - 1,
                                            cursor_expires_at);
        } else if (count > 0) {
            right_width = draw_position_right(dlg, dlg_h - 2, dlg_w - 1,
                                              cursor, count);
        }

        int shortcut_width = dlg_w - 4 - right_width;
        if (right_width > 0 && shortcut_width > 0) shortcut_width--;
        if (shortcut_width < 0) shortcut_width = 0;

        /* The right-hand content uses its own color pair. Restore the common
           footer pair before writing shortcuts so a temporary message never
           removes the navigation hints from the light-gray bar. */
        wattron(dlg, COLOR_PAIR(CP_STATUS));
        draw_marquee(dlg, dlg_h - 2, 2, shortcut_width,
                      multi_footer_shortcuts(is_url_list),
                      &footer_marquee);
        wattroff(dlg, COLOR_PAIR(CP_STATUS));

        wmove(dlg, list_y + (cursor - offset), 17);
        if (help_reopen_deferred) {
            /* The base and MULTI layers are already queued after resize.
               Keep them virtual until Help is drawn, then Help's wrefresh()
               presents all three layers in one physical update. */
            wnoutrefresh(dlg);
            help_reopen_deferred = 0;
        } else {
            wrefresh(dlg);
        }

        if (help_pending) {
            CsHelpResult help_result =
                dialog_show_help(is_url_list ? CS_HELP_MULTI_URL
                                             : CS_HELP_MULTI_FILES,
                                 &help_offset);

            if (help_result == CS_HELP_RESULT_RESIZE) {
                if (!multi_dialog_resize_window_deferred(&dlg,
                                                         &dlg_h, &dlg_w,
                                                         &dy, &dx,
                                                         &list_rows)) {
                    done = 1;
                    continue;
                }

                int resized_max_offset = count - list_rows;
                if (resized_max_offset < 0) resized_max_offset = 0;
                if (cursor < offset) offset = cursor;
                if (cursor >= offset + list_rows)
                    offset = cursor - list_rows + 1;
                if (offset > resized_max_offset)
                    offset = resized_max_offset;
                if (offset < 0) offset = 0;

                /* Keep Help logically open. The next iteration fully draws
                   the new MULTI geometry, queues it and immediately rebuilds
                   Help over it using the same terminal-size snapshot. */
                help_pending = 1;
                help_reopen_deferred = 1;
                multi_cursor_visible = 0;
            } else {
                help_pending = 0;
                help_offset = 0;
                multi_cursor_visible = 1;

                /* A resized MULTI may still carry clearok() from the geometry
                   rebuild. If that flag reaches the first refresh after Help
                   closes, ncurses physically clears the terminal before
                   repainting the base and MULTI layers, producing a visible
                   flash. Cancel every pending clear and rebuild both lower
                   layers only in the virtual screen. The next MULTI redraw
                   queues the dialog and commits the complete composition with
                   a single doupdate(). */
                clearok(stdscr, FALSE);
                clearok(dlg, FALSE);
                clearok(curscr, FALSE);
                touchwin(stdscr);
                redraw_deferred(stdscr);
                touchwin(dlg);
            }

            marquee_note_activity(&footer_marquee);
            continue;
        }

        int ch = wgetch(dlg);
        if (ch != ERR) {
            MULTI_CLEAR_STATUS();
            marquee_note_activity(&footer_marquee);
        } else {
            char background_message[CS_SHARE_MESSAGE_LEN] = {0};
            int background_success = 0;
            int64_t background_clip_id = -1;
            if (share_take_result_message(background_message,
                                          sizeof(background_message),
                                          &background_success,
                                          &background_clip_id)) {
                share_queue_completion(background_success,
                                       background_clip_id,
                                       background_message);
                if (background_message[0])
                    MULTI_SET_STATUS("%s", background_message);
                else
                    MULTI_SET_STATUS("Background task completed.");
            }
            continue;
        }

        switch (ch) {
            case KEY_RESIZE:
                if (!multi_dialog_resize_window(&dlg, &dlg_h, &dlg_w,
                                                &dy, &dx, &list_rows)) {
                    done = 1;
                    break;
                }

                {
                    int max_offset = count - list_rows;
                    if (max_offset < 0) max_offset = 0;

                    if (cursor < offset) offset = cursor;
                    if (cursor >= offset + list_rows)
                        offset = cursor - list_rows + 1;
                    if (offset > max_offset) offset = max_offset;
                    if (offset < 0) offset = 0;
                }
                break;

            case KEY_UP:
            case 'p':
            case 16:
                if (cursor > 0) cursor--;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_DOWN:
            case 'n':
            case 14:
                if (cursor + 1 < count) cursor++;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_SR:
                if (cursor > 0)
                    MULTI_EXTEND_RANGE(cursor - 1);
                break;

            case KEY_SF:
                if (cursor + 1 < count)
                    MULTI_EXTEND_RANGE(cursor + 1);
                break;

            case KEY_PPAGE:
                cursor -= MULTI_PAGE_SIZE();
                if (cursor < 0) cursor = 0;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_NPAGE:
                cursor += MULTI_PAGE_SIZE();
                if (cursor >= count) cursor = count - 1;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_SPREVIOUS:
                MULTI_EXTEND_RANGE(cursor - MULTI_PAGE_SIZE());
                break;

            case KEY_SNEXT:
                MULTI_EXTEND_RANGE(cursor + MULTI_PAGE_SIZE());
                break;

            case KEY_HOME:
                cursor = 0;
                offset = 0;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_END:
                cursor = count - 1;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_SHOME:
                MULTI_EXTEND_RANGE(0);
                offset = 0;
                break;

            case KEY_SEND:
                MULTI_EXTEND_RANGE(count - 1);
                break;

            case KEY_MOUSE:
                {
                    MEVENT event;
                    if (getmouse(&event) != OK) break;

#if NCURSES_MOUSE_VERSION > 1
                    if (event.bstate & BUTTON4_PRESSED) {
                        if (cursor > 0) cursor--;
                        else if (offset > 0) offset--;
                        break;
                    }

                    if (event.bstate & BUTTON5_PRESSED) {
                        if (cursor + 1 < count) cursor++;
                        break;
                    }
#endif

                    if (!(event.bstate & BUTTON1_PRESSED)) break;

                    int rel_y = event.y - dy;
                    int rel_x = event.x - dx;
                    if (rel_y < list_y || rel_y >= list_y + list_rows) break;
                    if (rel_x < 2 || rel_x >= dlg_w - 2) break;

                    int target = offset + (rel_y - list_y);
                    if (target < 0 || target >= count) break;

                    if (event.bstate & BUTTON_CTRL) {
                        cursor = target;
                        multi_sel_toggle(selected_items, count, target,
                                         &sel_mode, &sel_anchor, &sel_pivot);
                    } else {
                        struct timespec ts;
                        clock_gettime(CLOCK_MONOTONIC, &ts);
                        int64_t now = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
                        cursor = target;
                        MULTI_CLEAR_SELECTION();
                        if (target == last_click_index && (now - last_click_time) < 300)
                            ungetch('\n');
                        last_click_time  = now;
                        last_click_index = target;
                    }
                }
                break;

            case ' ':
                if (cursor >= 0 && cursor < count) {
                    int requested = MULTI_SELECTED_COUNT();
                    if (requested <= 0) requested = 1;

                    int opened = 0;
                    int rc = multi_open_items(items, count, selected_items,
                                              cursor, is_url_list,
                                              &opened);

                    if (rc == 1) {
                        if (MULTI_SELECTED_COUNT() > 0)
                            MULTI_CLEAR_SELECTION();

                        if (opened > 1)
                            MULTI_SET_STATUS("Opened %d items.", opened);
                        else
                            MULTI_SET_STATUS(is_url_list
                                ? "Opened URL with default browser."
                                : "Opened item with default application.");
                    } else if (rc == 0) {
                        MULTI_SET_STATUS(is_url_list
                            ? "Cannot open selection: one or more URLs are invalid."
                            : "Cannot open selection: one or more items no longer exist.");
                    } else if (rc == -2) {
                        MULTI_SET_STATUS("Cannot open: xdg-open is not installed.");
                    } else if (opened > 0) {
                        MULTI_SET_STATUS("Opened %d of %d items; selection was kept.",
                                         opened, requested);
                    } else {
                        MULTI_SET_STATUS(is_url_list
                            ? "Cannot open URL: no associated application."
                            : "Cannot open: no associated application.");
                    }
                }
                break;

            case '\n':
            case '\r':
            case KEY_ENTER:
                {
                    int copied_count = 0;
                    int missing_count = 0;
                    int selected_count_before_copy = MULTI_SELECTED_COUNT();
                    int64_t old_latest_id = db_get_latest_clip_id();

                    int copied_ok = is_url_list
                        ? multi_copy_urls_to_clipboard(items, count, selected_items,
                                                       cursor, &copied_count)
                        : multi_copy_paths_to_clipboard(items, count, selected_items,
                                                        cursor, &copied_count,
                                                        &missing_count);

                    if (copied_ok) {
                        changed = 1;
                        copied_to_new_entry = 1;
                        g_multi_copy_old_latest_id = old_latest_id;
                        if (copied_count > 1)
                            MULTI_SET_STATUS("Copied %d selected items to clipboard.", copied_count);
                        else
                            MULTI_SET_STATUS("Copied item to clipboard.");
                        done = 1;
                    } else {
                        if (!is_url_list && missing_count > 0) {
                            if (selected_count_before_copy > 0) {
                                MULTI_CLEAR_SELECTION();
                                MULTI_SET_STATUS("Cannot copy: one or more selected items no longer exist.");
                            } else {
                                MULTI_SET_STATUS("Cannot copy: item no longer exists.");
                            }
                        } else {
                            MULTI_SET_STATUS("Could not copy item to clipboard.");
                        }
                    }
                }
                break;

            case KEY_DC:
            case 127:
            case 8:
                if (cursor >= 0 && cursor < count) {
                    int selected_count = MULTI_SELECTED_COUNT();
                    int confirmed = 0;

                    if (db_clip_is_pinned(clip_id)) {
                        MULTI_SET_STATUS("This MULTI item is pinned. Unpin it before editing.");
                        break;
                    }

                    if (selected_count > 0) {
                        if (multi_selection_contains_pinned_entry(items, count,
                                                                  selected_items,
                                                                  is_url_list)) {
                            MULTI_SET_STATUS("Selection contains pinned items. Unpin them first.");
                            break;
                        }
                        confirmed = confirm_delete_multi_selection(selected_count,
                                                                   multi_dialog_child_resize,
                                                                   &resize_context);
                    } else {
                        if (db_multi_entry_is_pinned(items[cursor], is_url_list)) {
                            MULTI_SET_STATUS("This item is pinned. Unpin it first.");
                            break;
                        }
                        confirmed = confirm_delete_multi_path(cursor, items[cursor],
                                                            multi_dialog_child_resize,
                                                            &resize_context);
                    }

                    /* The embedded confirmation may have rebuilt this WINDOW
                       after KEY_RESIZE. Force the owner to be treated as fully
                       dirty; the next loop iteration starts with werase() and
                       reconstructs border, rows, preview and footer from the
                       current logical state instead of exposing modal remnants. */
                    touchwin(dlg);

                    if (!confirmed) {
                        break;
                    }

                    if (selected_count > 0) {
                        for (int i = count - 1; i >= 0; i--) {
                            if (selected_items[i]) {
                                multi_sel_remove_index(selected_items, &count, i,
                                                       &sel_mode, &sel_anchor, &sel_pivot);
                                cs_remove_path_from_list(items, &count, i);
                            }
                        }
                    } else {
                        multi_sel_remove_index(selected_items, &count, cursor,
                                               &sel_mode, &sel_anchor, &sel_pivot);
                        cs_remove_path_from_list(items, &count, cursor);
                    }

                    int update_ok = is_url_list
                        ? db_update_url_clip_items(clip_id, items, count)
                        : db_update_file_clip_paths(clip_id, items, count);

                    if (update_ok) {
                        changed = 1;
                        dialog_clip_type = db_get_type(clip_id);
                        free(dialog_mime_type);
                        dialog_mime_type = db_get_mime_type_alloc(clip_id);

                        if (clip_was_active) {
                            if (count > 0) {
                                int updated_type = dialog_clip_type;
                                if (updated_type >= 0)
                                    clipboard_set(clip_id, updated_type,
                                                  dialog_mime_type ? dialog_mime_type : "");
                            } else {
                                sync_system_clipboard_with_previous_active();
                            }
                        }

                        if (selected_count > 0)
                            MULTI_SET_STATUS("Deleted %d selected items.", selected_count);
                        else
                            MULTI_SET_STATUS("Deleted item.");

                        if (count <= 0 || count == 1) {
                            set_status_msg(local_status);
                            done = 1;
                        }
                    } else {
                        MULTI_SET_STATUS("Could not update clipboard item.");
                    }

                    if (cursor >= count) cursor = count - 1;
                    if (cursor < 0) cursor = 0;
                }
                break;

            case 7: /* Ctrl-G */
                if (!is_url_list) {
                    MULTI_SET_STATUS("Sharing is not available for FILE/FOLDER MULTI items.");
                    break;
                }

                if (cursor >= 0 && cursor < count) {
                    CsShareReply reply;
                    memset(&reply, 0, sizeof(reply));

                    if (MULTI_SELECTED_COUNT() > 0)
                        MULTI_CLEAR_SELECTION();

                    if (!send_inline_url_request(CS_SHARE_OP_GENERATE_INLINE,
                                                 items[cursor], &reply)) {
                        MULTI_SET_STATUS("Background service unavailable. Is the daemon running?");
                    } else if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
                        MULTI_SET_STATUS("Shortening this URL in background...");
                    } else if (reply.message[0]) {
                        MULTI_SET_STATUS("%s", reply.message);
                    } else {
                        MULTI_SET_STATUS("Share request was rejected.");
                    }
                }
                break;

            case 18: /* Ctrl-R */
                if (!is_url_list) {
                    MULTI_SET_STATUS("QR codes are not available for FILE/FOLDER MULTI items.");
                    break;
                }

                if (cursor >= 0 && cursor < count) {
                    CsShareReply reply;
                    memset(&reply, 0, sizeof(reply));

                    if (MULTI_SELECTED_COUNT() > 0)
                        MULTI_CLEAR_SELECTION();

                    if (!send_inline_url_request(CS_SHARE_OP_QR_INLINE, items[cursor], &reply)) {
                        MULTI_SET_STATUS("Background service unavailable. Is the daemon running?");
                    } else if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
                        MULTI_SET_STATUS("Generating SVG QR code for this URL...");
                    } else if (reply.message[0]) {
                        MULTI_SET_STATUS("%s", reply.message);
                    } else {
                        MULTI_SET_STATUS("QR request was rejected.");
                    }
                }
                break;

            case CS_KEY_HELP:
                multi_cursor_visible = 0;
                help_offset = 0;
                help_pending = 1;
                break;

            case 27:
                if (MULTI_SELECTED_COUNT() > 0) {
                    MULTI_CLEAR_SELECTION();
                } else {
                    done = 1;
                }
                break;

            default:
                break;
        }
    }

#undef MULTI_PAGE_SIZE
#undef MULTI_SELECTED_COUNT
#undef MULTI_CLEAR_SELECTION
#undef MULTI_SET_STATUS
#undef MULTI_CLEAR_STATUS
#undef MULTI_EXTEND_RANGE

    free(selected_items);
    free(dialog_mime_type);
    delwin(dlg);
    g_cursor = saved_main_cursor;
    g_offset = saved_main_offset;
    g_main_cursor_visible = previous_main_cursor_visible;
    redraw(stdscr);
    return copied_to_new_entry ? 2 : changed;
}

static char **cs_url_list_from_text_alloc(const char *text, int *out_count)
{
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

static void cs_free_string_list(char **items, int count)
{
    if (!items) return;
    for (int i = 0; i < count; i++)
        free(items[i]);
    free(items);
}

static char *db_write_image_to_temp_file_alloc(int64_t id, const char *mime_type)
{
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, "SELECT blob FROM clips WHERE id = ?;", -1, &stmt, NULL) != SQLITE_OK)
        return NULL;

    sqlite3_bind_int64(stmt, 1, id);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return NULL;
    }

    const void *data = sqlite3_column_blob(stmt, 0);
    int nbytes = sqlite3_column_bytes(stmt, 0);

    if (!data || nbytes <= 0) {
        sqlite3_finalize(stmt);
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
        sqlite3_finalize(stmt);
        return NULL;
    }

    const char *p = (const char *)data;
    int rem = nbytes;
    int ok = 1;

    while (rem > 0) {
        ssize_t n = write(fd, p, (size_t)rem);
        if (n <= 0) { ok = 0; break; }
        p += n;
        rem -= (int)n;
    }

    close(fd);
    sqlite3_finalize(stmt);

    if (!ok) {
        unlink(path);
        return NULL;
    }

    return strdup(path);
}

static char *cs_write_text_to_temp_file_alloc(int64_t id, const char *text)
{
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
        if (n == 0) {
            ok = 0;
            break;
        }
        p += n;
        rem -= (size_t)n;
    }

    if (close(fd) < 0)
        ok = 0;

    if (!ok) {
        unlink(path);
        return NULL;
    }

    return strdup(path);
}

static char *cs_read_text_file_alloc(const char *path, size_t max_bytes)
{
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
    while (used + 1 < cap) {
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

    char extra;
    ssize_t extra_read = read(fd, &extra, 1);
    close(fd);
    if (extra_read > 0) {
        free(buf);
        return NULL;
    }

    buf[used] = '\0';
    return buf;
}

static int cs_spawn_editor_wait(const char *command, const char *path)
{
    if (!command || !command[0] || !path || !path[0]) return -2;

    wordexp_t words;
    memset(&words, 0, sizeof(words));
    int wr = wordexp(command, &words, WRDE_NOCMD);
    if (wr != 0 || words.we_wordc == 0) {
        if (wr == 0) wordfree(&words);
        return -2;
    }

    char **argv = calloc(words.we_wordc + 2, sizeof(char *));
    if (!argv) {
        wordfree(&words);
        return -1;
    }

    for (size_t i = 0; i < words.we_wordc; i++)
        argv[i] = words.we_wordv[i];
    argv[words.we_wordc] = (char *)path;
    argv[words.we_wordc + 1] = NULL;

    def_prog_mode();
    endwin();

    pid_t pid = fork();
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(errno == ENOENT ? 127 : 126);
    }

    int status = 0;
    int result = -1;
    int waited = 0;
    if (pid > 0) {
        for (;;) {
            pid_t waited_pid = waitpid(pid, &status, 0);
            if (waited_pid == pid) {
                waited = 1;
                break;
            }
            if (waited_pid < 0 && errno == EINTR)
                continue;
            break;
        }

        if (waited && WIFEXITED(status))
            result = WEXITSTATUS(status);
        else if (waited && WIFSIGNALED(status))
            result = 128 + WTERMSIG(status);
    }

    reset_prog_mode();
    clearok(stdscr, TRUE);
    refresh();

    free(argv);
    wordfree(&words);
    return result;
}


static int cs_spawn_xdg_open(const char *target)
{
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
    if (waitpid(pid, &status, 0) < 0) return -1;

    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int action_open_or_edit_text(const Clip *clip)
{
    if (!clip || clip->type != CS_TYPE_TEXT) return 0;

    char *original = db_get_text(clip->id);
    if (!original) {
        set_status_msg(" Cannot open text: item content is unavailable. ");
        return 0;
    }

    char *temp_path = cs_write_text_to_temp_file_alloc(clip->id, original);
    if (!temp_path) {
        free(original);
        set_status_msg(" Cannot open text: failed to create temporary file. ");
        return 0;
    }

    const char *editor = getenv("VISUAL");
    if (!editor || !editor[0])
        editor = getenv("EDITOR");

    if (!editor || !editor[0]) {
        int rc = cs_spawn_xdg_open(temp_path);
        free(original);

        if (rc == 0) {
            free(temp_path);
            set_status_msg(" Opened in view-only mode; set VISUAL or EDITOR to enable editing. ");
            return 1;
        }

        unlink(temp_path);
        free(temp_path);
        if (rc == 127)
            set_status_msg(" Cannot open text: xdg-open is not installed. ");
        else
            set_status_msg(" Cannot open text: no associated application. ");
        return 0;
    }

    int rc = cs_spawn_editor_wait(editor, temp_path);
    if (rc != 0) {
        unlink(temp_path);
        free(temp_path);
        free(original);

        if (rc == -2)
            set_status_msg(" VISUAL or EDITOR contains an invalid command. ");
        else if (rc == 127)
            set_status_msg(" The configured editor was not found. ");
        else
            set_status_msg(" The editor closed with an error; text was not changed. ");
        return 0;
    }

    char *edited = cs_read_text_file_alloc(temp_path, 8U * 1024U * 1024U);
    unlink(temp_path);
    free(temp_path);

    if (!edited) {
        free(original);
        set_status_msg(" Cannot save text: the edited file is unreadable or too large. ");
        return 0;
    }

    if (strcmp(original, edited) == 0) {
        free(edited);
        free(original);
        set_status_msg(" Text closed without changes. ");
        return 1;
    }

    if (cs_text_is_only_whitespace(edited)) {
        free(edited);
        free(original);
        set_status_msg(" Empty text was not saved. ");
        return 0;
    }

    int64_t edited_id = clip->id;
    int was_active = cs_db_get_active_clip_id(g_db) == edited_id;
    int new_type = CS_TYPE_TEXT;
    const char *new_mime = "text/plain;charset=utf-8";
    const char *stored_text = edited;
    char *normalized_urls = cs_normalize_url_list_alloc(edited, 0);
    char **url_items = NULL;
    int url_count = 0;
    int update_ok = 0;

    if (normalized_urls) {
        url_items = cs_url_list_from_text_alloc(normalized_urls, &url_count);
        if (!url_items || url_count <= 0) {
            cs_free_string_list(url_items, url_count);
            free(normalized_urls);
            free(edited);
            free(original);
            set_status_msg(" Cannot save text: URL classification failed. ");
            return 0;
        }

        new_type = (url_count > 1) ? CS_TYPE_MULTI : CS_TYPE_URL;
        new_mime = (url_count > 1)
            ? CS_MIME_MULTI_URL
            : "text/plain;charset=utf-8";
        stored_text = normalized_urls;
        update_ok = db_update_url_clip_items(edited_id, url_items, url_count);
    } else {
        update_ok = db_update_text_clip(edited_id, edited);
    }

    if (!update_ok) {
        cs_free_string_list(url_items, url_count);
        free(normalized_urls);
        free(edited);
        free(original);
        set_status_msg(" Cannot save text: database update failed. ");
        return 0;
    }

    int clipboard_ok = 1;
    if (was_active) {
        if (!db_set_edited_text_guard(edited_id, stored_text) ||
            !clipboard_set(edited_id, new_type, new_mime)) {
            db_clear_edited_text_guard();
            clipboard_ok = 0;
        }
    }

    cs_free_string_list(url_items, url_count);
    free(normalized_urls);
    free(edited);
    free(original);

    clips_load();
    int still_visible = focus_clip_id_after_load(edited_id);

    if (!clipboard_ok) {
        set_status_msg(" Item updated, but the active clipboard could not be refreshed. ");
    } else if (!still_visible && g_search_query[0]) {
        set_status_msg(" Item updated; it no longer matches the search. ");
    } else if (new_type == CS_TYPE_MULTI) {
        set_status_msg(" Text updated and converted to URL MULTI. ");
    } else if (new_type == CS_TYPE_URL) {
        set_status_msg(" Text updated and converted to URL. ");
    } else {
        set_status_msg(" Text updated successfully. ");
    }

    return 1;
}

typedef struct {
    char *target;
    int is_temp;
    int is_path;
    int remove_temp;
} CsOpenTarget;

typedef struct {
    CsOpenTarget *items;
    int count;
    int capacity;
} CsOpenPlan;

static void cs_open_plan_free(CsOpenPlan *plan) {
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
        int next_capacity = plan->capacity ? plan->capacity * 2 : 16;
        CsOpenTarget *tmp = realloc(plan->items,
            (size_t)next_capacity * sizeof(*plan->items));
        if (!tmp) {
            if (is_temp) unlink(target);
            free(target);
            return 0;
        }
        plan->items = tmp;
        plan->capacity = next_capacity;
    }

    plan->items[plan->count++] = (CsOpenTarget) {
        .target = target,
        .is_temp = is_temp,
        .is_path = is_path,
        .remove_temp = is_temp,
    };
    return 1;
}

static int cs_open_plan_add_urls(CsOpenPlan *plan, int64_t clip_id) {
    char *text = db_get_text(clip_id);
    int count = 0;
    char **urls = cs_url_list_from_text_alloc(text, &count);
    free(text);

    if (!urls || count <= 0) {
        cs_free_string_list(urls, count);
        return 0;
    }

    int ok = 1;
    for (int i = 0; i < count; i++) {
        char *copy = strdup(urls[i]);
        if (!copy) {
            ok = 0;
            break;
        }
        if (!cs_open_plan_append(plan, copy, 0, 0)) {
            ok = 0;
            break;
        }
    }

    cs_free_string_list(urls, count);
    return ok;
}

static int cs_open_plan_add_paths(CsOpenPlan *plan, int64_t clip_id) {
    char *text = db_get_text(clip_id);
    int count = 0;
    char **paths = cs_file_paths_from_payload_alloc(text, &count);
    free(text);

    if (!paths || count <= 0) {
        cs_free_path_list(paths, count);
        return 0;
    }

    int ok = 1;
    for (int i = 0; i < count; i++) {
        if (access(paths[i], F_OK) != 0) {
            ok = 0;
            break;
        }

        char *copy = strdup(paths[i]);
        if (!copy) {
            ok = 0;
            break;
        }
        if (!cs_open_plan_append(plan, copy, 0, 1)) {
            ok = 0;
            break;
        }
    }

    cs_free_path_list(paths, count);
    return ok;
}

static int cs_open_plan_add_clip(CsOpenPlan *plan, const Clip *clip) {
    if (!plan || !clip) return 0;

    if (clip->type == CS_TYPE_TEXT)
        return -1;

    if (clip->type == CS_TYPE_IMAGE) {
        char *path = db_write_image_to_temp_file_alloc(clip->id,
                                                       clip->mime_type);
        return path && cs_open_plan_append(plan, path, 1, 0);
    }

    if (clip->type == CS_TYPE_URL || clip_is_multi_url(clip))
        return cs_open_plan_add_urls(plan, clip->id);

    if (clip->type == CS_TYPE_FILE || clip->type == CS_TYPE_FOLDER ||
        clip->type == CS_TYPE_MULTI) {
        return cs_open_plan_add_paths(plan, clip->id);
    }

    return 0;
}

static int cs_open_plan_run(CsOpenPlan *plan) {
    if (!plan) return 0;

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
            db_set_opened_paths_guard(paths, path_count);
            free(paths);
        }
    }

    int opened = 0;
    int failed = 0;
    int missing_xdg_open = 0;

    for (int i = 0; i < plan->count; i++) {
        int rc = cs_spawn_xdg_open(plan->items[i].target);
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
        set_status_msg(" Cannot open selected items: xdg-open is not installed. ");
    } else if (opened > 0 && failed == 0) {
        char message[80];
        snprintf(message, sizeof(message), " Opened %d items. ", opened);
        set_status_msg(message);
    } else if (opened > 0) {
        char message[96];
        snprintf(message, sizeof(message),
                 " Opened %d items; %d could not be opened. ", opened, failed);
        set_status_msg(message);
    } else if (failed > 0) {
        set_status_msg(" None of the selected items could be opened. ");
    } else {
        set_status_msg(" No openable item was selected. ");
    }

    return plan->count > 0 && opened == plan->count && failed == 0;
}

static int action_open_single(const Clip *c) {
    if (!c) return 0;

    char *target = NULL;
    int target_is_temp = 0;

    if (c->type == CS_TYPE_TEXT) {
        return action_open_or_edit_text(c);
    } else if (c->type == CS_TYPE_IMAGE) {
        target = db_write_image_to_temp_file_alloc(c->id, c->mime_type);
        if (!target) {
            set_status_msg(" Cannot open image: failed to create temporary file. ");
            return 0;
        }
        target_is_temp = 1;
    } else if (c->type == CS_TYPE_FILE || c->type == CS_TYPE_FOLDER ||
               (c->type == CS_TYPE_MULTI && !clip_is_multi_url(c))) {
        char *txt = db_get_text(c->id);
        int path_count = cs_count_file_paths_in_payload(txt);

        if (path_count > 1) {
            int npaths = 0;
            char **paths = cs_file_paths_from_payload_alloc(txt, &npaths);
            free(txt);

            if (!paths || npaths <= 1) {
                cs_free_path_list(paths, npaths);
                set_status_msg(" Cannot read multiple file clipboard. ");
                return 0;
            }

            int changed = dialog_show_multi_list("Multiple file clipboard", c->id,
                                                 paths, npaths, 0);
            cs_free_path_list(paths, npaths);
            if (changed == 2)
                focus_new_clip_after_daemon_capture(g_multi_copy_old_latest_id);
            else if (changed)
                clips_reload_and_focus_restored_active();
            return 1;
        }

        target = cs_first_file_path_from_payload_alloc(txt);
        free(txt);

        if (!target || access(target, F_OK) != 0) {
            free(target);
            set_status_msg(" Cannot open: file or folder no longer exists. ");
            return 0;
        }
    } else if (clip_is_multi_url(c)) {
        char *txt = db_get_text(c->id);
        int nurls = 0;
        char **urls = cs_url_list_from_text_alloc(txt, &nurls);
        free(txt);

        if (!urls || nurls <= 0) {
            cs_free_string_list(urls, nurls);
            set_status_msg(" Cannot read multiple URL clipboard. ");
            return 0;
        }

        int changed = dialog_show_multi_list("Multiple URL clipboard", c->id,
                                             urls, nurls, 1);
        cs_free_string_list(urls, nurls);
        if (changed == 2)
            focus_new_clip_after_daemon_capture(g_multi_copy_old_latest_id);
        else if (changed)
            clips_reload_and_focus_restored_active();
        return 1;
    } else if (c->type == CS_TYPE_URL) {
        char *txt = db_get_text(c->id);
        int nurls = 0;
        char **urls = cs_url_list_from_text_alloc(txt, &nurls);
        free(txt);

        if (!urls || nurls <= 0) {
            cs_free_string_list(urls, nurls);
            set_status_msg(" Cannot open URL: empty URL. ");
            return 0;
        }

        target = strdup(urls[0]);
        cs_free_string_list(urls, nurls);

        if (!target) {
            set_status_msg(" Cannot open URL: empty URL. ");
            return 0;
        }
    } else {
        set_status_msg(" Only TEXT, IMAGE, FILE, FOLDER, MULTI and URL items can be opened. ");
        return 0;
    }

    if (!target_is_temp &&
        (c->type == CS_TYPE_FILE || c->type == CS_TYPE_FOLDER)) {
        db_set_opened_path_guard(target);
    }

    int rc = cs_spawn_xdg_open(target);
    if (target_is_temp && rc != 0)
        unlink(target);
    free(target);

    if (rc == 0) {
        set_status_msg(" Opened with default application. ");
        return 1;
    }

    if (rc == 127) {
        set_status_msg(" Cannot open: xdg-open is not installed. ");
    } else {
        set_status_msg(" Cannot open: no associated application for this type. ");
    }

    return 0;
}

static Clip *selected_single_clip(void) {
    for (int i = 0; i < g_nclips; i++)
        if (sel_is_selected_idx(i))
            return &g_clips[i];
    return NULL;
}

int action_open_current(void) {
    if (g_nclips == 0 || g_cursor < 0 || g_cursor >= g_nclips) return 0;

    int selected_count = sel_count();
    if (selected_count <= 0)
        return action_open_single(&g_clips[g_cursor]);

    if (selected_count == 1) {
        Clip *selected = selected_single_clip();
        if (!selected) selected = &g_clips[g_cursor];

        int opened = action_open_single(selected);
        if (opened)
            clear_selection();
        return opened;
    }

    for (int i = 0; i < g_nclips; i++) {
        if (sel_is_selected_idx(i) && g_clips[i].type == CS_TYPE_TEXT) {
            set_status_msg(" TEXT items can only be edited one at a time. ");
            return 0;
        }
    }

    CsOpenPlan plan = {0};
    int ok = 1;
    for (int i = 0; i < g_nclips; i++) {
        if (!sel_is_selected_idx(i)) continue;
        int added = cs_open_plan_add_clip(&plan, &g_clips[i]);
        if (added <= 0) {
            ok = 0;
            break;
        }
    }

    if (!ok) {
        cs_open_plan_free(&plan);
        set_status_msg(" Could not prepare all selected items for opening. ");
        return 0;
    }

    int opened_all = cs_open_plan_run(&plan);
    cs_open_plan_free(&plan);

    if (opened_all)
        clear_selection();
    return opened_all;
}

int action_copy(void) {
    if (g_nclips == 0) return 0;
    int n = sel_count();

    if (n <= 1) {
        int64_t target_id;
        if (n == 1 && g_sel_mode == SEL_RANGE) {
            int lo = g_sel_anchor < g_sel_pivot ? g_sel_anchor : g_sel_pivot;
            target_id = g_clips[lo].id;
        } else if (n == 1 && g_sel_mode == SEL_MANUAL) {
            target_id = g_selected_ids[0];
        } else {
            target_id = g_clips[g_cursor].id;
        }
        
        Clip *c = NULL;
        for (int i = 0; i < g_nclips; i++) {
            if (g_clips[i].id == target_id) { c = &g_clips[i]; break; }
        }
        
        if (c) {
            if (c->type == CS_TYPE_MULTI && !clip_is_multi_url(c)) {
                int valid = 0;
                int missing = 0;

                if (clip_all_paths_missing(c)) {
                    set_status_msg(" Cannot copy: all items no longer exist. ");
                    clear_selection();
                    return 0;
                }

                if (clip_has_missing_path(c)) {
                    int ok = copy_multi_clip_valid_paths(c->id, &valid, &missing);

                    if (!ok || valid <= 0) {
                        set_status_msg(" Cannot copy: all items no longer exist. ");
                        clear_selection();
                        return 0;
                    }

                    db_touch_clip(c->id);
                    set_status_msg(" Copied valid items; some items are missing. ");
                    return 1;
                }
            } else if (c->type == CS_TYPE_FILE || c->type == CS_TYPE_FOLDER) {
                char *txt = db_get_text(c->id);
                int ok = check_files_exist(txt);
                free(txt);
                
                if (!ok) {
                    set_status_msg(" Cannot copy: file or folder no longer exists. ");
                    clear_selection();
                    return 0;
                }
            }

            db_touch_clip(c->id);
            return clipboard_set(c->id, c->type, c->mime_type);
        }
        return 0;
    }

    int64_t *ids = malloc((size_t)n * sizeof(int64_t));
    if (!ids) return 0;
    int count = 0;

    if (g_sel_mode == SEL_RANGE) {
        int lo = g_sel_anchor < g_sel_pivot ? g_sel_anchor : g_sel_pivot;
        int hi = g_sel_anchor < g_sel_pivot ? g_sel_pivot  : g_sel_anchor;
        for (int i = lo; i <= hi && count < n; i++)
            ids[count++] = g_clips[i].id;
    } else {
        for (int i = 0; i < g_num_selected; i++)
            ids[count++] = g_selected_ids[i];
    }

    int has_text = 0, has_url = 0, has_file = 0, has_img = 0;
    for (int i = 0; i < count; i++) {
        int type = db_get_type(ids[i]);
        if (type == CS_TYPE_TEXT) has_text = 1;
        else if (type == CS_TYPE_URL) has_url = 1;
        else if (type == CS_TYPE_MULTI) {
            char *mime = db_get_mime_type_alloc(ids[i]);
            if (cs_mime_is_multi_url(mime)) has_url = 1;
            else                            has_file = 1;
            free(mime);
        }
        else if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER) has_file = 1;
        else if (type == CS_TYPE_IMAGE) has_img = 1;
    }

    if (has_img) {
        set_status_msg("Cannot copy multiple items if one is an IMAGE.");
        clear_selection();
        free(ids);
        return 0;
    }
    if ((has_text || has_url) && has_file) {
        set_status_msg("Cannot copy mixed TEXT/URL and FILE/FOLDER types.");
        clear_selection();
        free(ids);
        return 0;
    }

    if (has_file) {
        int selected_has_missing_multi = 0;

        for (int i = 0; i < count; i++) {
            int type = db_get_type(ids[i]);

            if (type == CS_TYPE_MULTI) {
                Clip tmp = {0};
                tmp.id = ids[i];
                tmp.type = CS_TYPE_MULTI;

                if (clip_all_paths_missing(&tmp)) {
                    set_status_msg(" Cannot copy: one or more selected items no longer exist. ");
                    clear_selection();
                    free(ids);
                    return 0;
                }

                if (clip_has_missing_path(&tmp))
                    selected_has_missing_multi = 1;

                continue;
            }

            if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER) {
                char *txt = db_get_text(ids[i]);
                int ok = check_files_exist(txt);
                free(txt);
                
                if (!ok) {
                    set_status_msg(" Cannot copy: One or more selected items no longer exist. ");
                    clear_selection();
                    free(ids);
                    return 0;
                }
            }
        }

        if (selected_has_missing_multi)
            set_status_msg(" Copied valid items; some MULTI items have missing paths. ");
    }

    size_t buf_sz = 1024 * 64;
    char *buf = malloc(buf_sz);
    if (!buf) { free(ids); return 0; }
    buf[0] = '\0';
    size_t pos = 0;

    for (int i = count - 1; i >= 0; i--) {
        char *txt = db_get_text(ids[i]);
        if (txt) {
            int type = db_get_type(ids[i]);

            if (has_file && type == CS_TYPE_MULTI) {
                int path_count = 0;
                char **paths = cs_file_paths_from_payload_alloc(txt, &path_count);

                for (int pidx = 0; pidx < path_count; pidx++) {
                    if (cs_path_type_from_path(paths[pidx]) < 0)
                        continue;

                    size_t len = strlen(paths[pidx]);
                    if (pos + len + 2 > buf_sz) {
                        buf_sz = (pos + len + 2) * 2;
                        char *tmp_buf = realloc(buf, buf_sz);
                        if (!tmp_buf) {
                            cs_free_path_list(paths, path_count);
                            free(buf); free(txt); free(ids); return 0;
                        }
                        buf = tmp_buf;
                    }

                    if (pos > 0) buf[pos++] = '\n';
                    memcpy(buf + pos, paths[pidx], len);
                    pos += len;
                    buf[pos] = '\0';
                }

                cs_free_path_list(paths, path_count);
            } else {
                size_t len = strlen(txt);
                if (pos + len + 2 > buf_sz) {
                    buf_sz = (pos + len + 2) * 2;
                    char *tmp_buf = realloc(buf, buf_sz);
                    if (!tmp_buf) { free(buf); free(txt); free(ids); return 0; }
                    buf = tmp_buf;
                }

                if (pos > 0) buf[pos++] = '\n';
                memcpy(buf + pos, txt, len);
                pos += len;
                buf[pos] = '\0';
            }

            free(txt);
        }
    }
    free(ids);

    int ok = 0;
    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    if (has_file) {
        size_t gnome_len = 0;
        char *gnome_payload = build_gnome_file_payload(buf, &gnome_len);
        if (gnome_payload) {
            ok = clipboard_pipe(gnome_payload, (int)gnome_len,
                                "x-special/gnome-copied-files",
                                wayland_display, x_display);

            if (!ok) {
                const char *uri_start = strchr(gnome_payload, '\n');
                if (uri_start && uri_start[1]) {
                    uri_start++;
                    size_t uri_len = gnome_len - (size_t)(uri_start - gnome_payload);
                    ok = clipboard_pipe(uri_start, (int)uri_len, "text/uri-list", wayland_display, x_display);
                }
            }
            free(gnome_payload);
        }
    } else if (has_url && !has_text) {
        db_set_multi_url_guard(buf);
        ok = clipboard_pipe(buf, (int)pos, "text/plain;charset=utf-8",
                            wayland_display, x_display);
        if (!ok)
            db_clear_multi_url_guard();
    } else {
        ok = clipboard_pipe(buf, (int)pos, "text/plain", wayland_display, x_display);
    }

    free(buf);
    return ok;
}

void handle_mouse_event(void) {
    MEVENT event;
    if (getmouse(&event) != OK) return;

#if NCURSES_MOUSE_VERSION > 1
    if (event.bstate & BUTTON4_PRESSED) {
        if (g_cursor > 0) g_cursor--;
        else if (g_offset > 0) g_offset--;
        return;
    }
    
    if (event.bstate & BUTTON5_PRESSED) {
        if (g_cursor < g_nclips - 1) g_cursor++;
        return;
    }
#endif

    if (!(event.bstate & BUTTON1_PRESSED)) return;

    int clicked_row = event.y - 1;
    if (clicked_row < 0) return;
    int target = g_offset + clicked_row;
    if (target < 0 || target >= g_nclips) return;

    if (event.bstate & BUTTON_SHIFT) {
        int anchor = (g_sel_mode == SEL_RANGE) ? g_sel_anchor : g_cursor;
        sel_range_extend(anchor, target);
        g_cursor = target;
    } else if (event.bstate & BUTTON_CTRL) {
		int previous = g_cursor;

		if (previous >= 0 &&
			previous < g_nclips &&
			!sel_is_selected_idx(previous))
 			toggle_selected(g_clips[previous].id);

		g_cursor = target;
		toggle_selected(g_clips[target].id);
    } else {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t now = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        g_cursor = target;
        clear_selection();
        if (target == g_last_click_index && (now - g_last_click_time) < 300)
            ungetch('\n');
        g_last_click_time  = now;
        g_last_click_index = target;
    }
}


