/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * clipstar-actions.c - item manipulation, opening, copying and multi-item UI.
 */

#include "clipstar-internal.h"

int check_files_exist(const char *text) {
    return cs_ops_check_files_exist(text);
}

static char *cs_first_file_path_from_payload_alloc(const char *text) {
    return cs_ops_first_file_path_from_payload_alloc(text);
}

static int cs_count_file_paths_in_payload(const char *text) {
    return cs_ops_count_file_paths_in_payload(text);
}

char **cs_file_paths_from_payload_alloc(const char *text, int *out_count) {
    return cs_ops_file_paths_from_payload_alloc(text, out_count);
}

void cs_free_path_list(char **paths, int count) {
    cs_ops_free_string_list(paths, count);
}

static int db_clip_is_pinned(int64_t clip_id) {
    return cs_core_clip_is_pinned(&g_core, clip_id);
}

static int db_multi_entry_is_pinned(const char *item, int is_url_list) {
    return cs_ops_multi_entry_is_pinned(&g_core, item, is_url_list);
}

static int multi_selection_contains_pinned_entry(char **items, int count,
                                                 const int *selected,
                                                 int is_url_list) {
    return cs_ops_multi_selection_contains_pinned(&g_core, items, count,
                                                  selected, is_url_list);
}

int cs_path_type_from_path(const char *path) {
    return cs_ops_path_type_from_path(path);
}

static int db_update_file_clip_paths(int64_t clip_id, char **paths, int count) {
    return cs_ops_update_file_clip_paths(&g_core, clip_id, paths, count);
}

static int db_update_url_clip_items(int64_t clip_id, char **urls, int count) {
    return cs_ops_update_url_clip_items(&g_core, clip_id, urls, count);
}

static void cs_remove_path_from_list(char **paths, int *count, int idx) {
    cs_ops_remove_string_from_list(paths, count, idx);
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
                            int *out_opened) {
    return cs_ops_multi_open_items(&g_core, items, count, selected, cursor,
                                   is_url_list, out_opened);
}

static int multi_copy_paths_to_clipboard(char **paths, int count,
                                         const int *selected, int cursor,
                                         int *out_copied_count,
                                         int *out_missing_count) {
    return cs_ops_copy_multi_paths(&g_core, paths, count, selected, cursor,
                                   out_copied_count, out_missing_count);
}

static int multi_copy_urls_to_clipboard(char **urls, int count,
                                        const int *selected, int cursor,
                                        int *out_copied_count) {
    return cs_ops_copy_multi_urls(&g_core, urls, count, selected, cursor,
                                  out_copied_count);
}

static int multi_paths_count_valid(char **paths, int count) {
    return cs_ops_multi_paths_count_valid(paths, count);
}

static int multi_paths_count_missing(char **paths, int count) {
    return cs_ops_multi_paths_count_missing(paths, count);
}

static int multi_paths_all_missing(char **paths, int count) {
    return cs_ops_multi_paths_all_missing(paths, count);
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

static void multi_sel_range_extend_view(int *selected, int total_count,
                                        const CsListMatch *view_matches,
                                        int view_count,
                                        int anchor, int pivot,
                                        SelMode *mode)
{
    if (!selected || total_count <= 0 || !view_matches || view_count <= 0) return;
    if (anchor < 0) anchor = 0;
    if (anchor >= view_count) anchor = view_count - 1;
    if (pivot < 0) pivot = 0;
    if (pivot >= view_count) pivot = view_count - 1;

    memset(selected, 0, (size_t)total_count * sizeof(int));

    int lo = anchor < pivot ? anchor : pivot;
    int hi = anchor < pivot ? pivot  : anchor;
    for (int v = lo; v <= hi; v++) {
        int orig = view_matches[v].index;
        if (orig >= 0 && orig < total_count)
            selected[orig] = 1;
    }

    if (mode) *mode = SEL_RANGE;
}

static void multi_sel_toggle_view(int *selected, int total_count,
                                  int orig_idx, int view_idx,
                                  SelMode *mode, int *anchor, int *pivot)
{
    if (!selected || orig_idx < 0 || orig_idx >= total_count) return;

    selected[orig_idx] = !selected[orig_idx];

    if (multi_sel_count(selected, total_count) > 0) {
        if (mode) *mode = SEL_MANUAL;
        if (anchor) *anchor = view_idx;
        if (pivot) *pivot = view_idx;
    } else {
        multi_sel_clear(selected, total_count, mode, anchor, pivot);
    }
}

static void multi_rebuild_view(char **items, int count, int is_url_list,
                               int search_active, const CsSearchInput *search_input,
                               CsListMatch *view_matches, int *out_view_count)
{
    if (!out_view_count) return;
    *out_view_count = 0;
    if (!items || count <= 0 || !view_matches) return;

    if (!search_active || !search_input) {
        for (int i = 0; i < count; i++) {
            view_matches[i].index = i;
            view_matches[i].fuzzy_score = 1;
            view_matches[i].match_count = 0;
        }
        *out_view_count = count;
        return;
    }

    *out_view_count = cs_fuzzy_filter_strings(
        (const char *const *)items, count,
        search_input->query, is_url_list,
        view_matches, count);
}

static void multi_dialog_draw_header(WINDOW *dlg, int dlg_w,
                                     const char *title,
                                     int search_active,
                                     CsSearchInput *search_input,
                                     int view_count, int total_count,
                                     int show_cursor)
{
    int header_pair = search_active ? CP_SEARCH_HEADER : CP_HEADER;

    wattron(dlg, COLOR_PAIR(header_pair) | A_BOLD);
    box(dlg, 0, 0);
    if (search_active && search_input) {
        wattroff(dlg, COLOR_PAIR(header_pair) | A_BOLD);
        char prefix[64];
        snprintf(prefix, sizeof(prefix), " Search (%d/%d): ",
                 view_count, total_count);
        draw_search_input_bar(dlg, 0, 2, dlg_w - 4,
                              prefix,
                              search_input->query, search_input->len,
                              search_input->pos, &search_input->view_start_byte,
                              show_cursor, header_pair);
    } else {
        char title_buf[128];
        snprintf(title_buf, sizeof(title_buf), " %s ",
                 title ? title : "Clipboard items");
        mvwaddstr_trunc(dlg, 0, 2, title_buf, dlg_w - 4);
        wattroff(dlg, COLOR_PAIR(header_pair) | A_BOLD);
    }
}

static void multi_dialog_draw_rows(WINDOW *dlg, int list_y, int list_rows, int dlg_w,
                                   char **items, int total_count, int is_url_list,
                                   const int *selected_items,
                                   const CsListMatch *view_matches, int view_count,
                                   int cursor, int offset, int cursor_visible,
                                   int search_active,
                                   const CsSearchInput *search_input)
{
    int hide_search_cursor = (search_active &&
                              (!search_input || search_input->query[0] == '\0'));

    for (int i = 0; i < list_rows; i++) {
        int v = offset + i;
        int y = list_y + i;
        int row_focused = cursor_visible && !hide_search_cursor &&
                          (v < view_count) && (v == cursor);

        if (row_focused)
            wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else
            wattron(dlg, COLOR_PAIR(CP_NORMAL));

        mvwhline(dlg, y, 1, ' ', dlg_w - 2);

        if (v < view_count && items && view_matches) {
            int orig_idx = view_matches[v].index;
            if (orig_idx >= 0 && orig_idx < total_count) {
                int marked = selected_items && selected_items[orig_idx] != 0;
                int ptype = is_url_list
                    ? CS_TYPE_URL : cs_path_type_from_path(items[orig_idx]);
                int kind_color = is_url_list              ? CP_TYPE_URL :
                                 (ptype == CS_TYPE_FOLDER) ? CP_TYPE_FOLDER :
                                 (ptype == CS_TYPE_FILE)   ? CP_TYPE_FILE : CP_ERROR;
                const char *kind = is_url_list              ? "URL" :
                                   (ptype == CS_TYPE_FOLDER) ? "FOLDER" :
                                   (ptype == CS_TYPE_FILE)   ? "FILE" : "MISSING";

                mvwprintw(dlg, y, 3, "%c%3d", marked ? '*' : ' ', v + 1);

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

                if (search_active && search_input && search_input->query[0] &&
                    view_matches[v].match_count > 0) {
                    attr_t base = (attr_t)(row_focused
                        ? (COLOR_PAIR(CP_SELECTED) | A_BOLD)
                        : COLOR_PAIR(CP_NORMAL));
                    mvwaddstr_trunc_highlight(
                        dlg, y, 17, items[orig_idx], dlg_w - 19,
                        base,
                        view_matches[v].match_pos,
                        view_matches[v].match_len,
                        view_matches[v].match_count);
                } else {
                    mvwaddstr_trunc(dlg, y, 17, items[orig_idx], dlg_w - 19);
                }
            }
        }

        if (row_focused)
            wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else
            wattroff(dlg, COLOR_PAIR(CP_NORMAL));
    }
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
    CsListMatch *view_matches;
    int *view_count;
    int *search_active;
    CsSearchInput *search_input;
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
    int view_count = ctx->view_count ? *ctx->view_count : count;
    int search_active = ctx->search_active ? *ctx->search_active : 0;
    int cursor = *ctx->cursor;
    int offset = *ctx->offset;

    if (view_count > 0) {
        if (cursor < 0) cursor = 0;
        if (cursor >= view_count) cursor = view_count - 1;

        int max_offset = view_count - list_rows;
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

    multi_dialog_draw_header(dlg, dlg_w, ctx->title,
                             search_active, ctx->search_input,
                             view_count, count, 0);

    multi_dialog_draw_rows(dlg, 1, list_rows, dlg_w,
                           ctx->items, count, ctx->is_url_list,
                           ctx->selected_items,
                           ctx->view_matches, view_count,
                           cursor, offset, 1,
                           search_active, ctx->search_input);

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
    else if (view_count > 0)
        right_width = draw_position_right(dlg, dlg_h - 2, dlg_w - 1,
                                          cursor, view_count);

    int shortcut_width = dlg_w - 4 - right_width;
    if (right_width > 0 && shortcut_width > 0) shortcut_width--;
    if (shortcut_width < 0) shortcut_width = 0;

    /* draw_*_right() temporarily installs its own color pair. ncurses color
       pairs are not stacked, so explicitly restore the MULTI footer pair
       before painting the navigation shortcuts after a modal resize. */
    wattron(dlg, COLOR_PAIR(CP_STATUS));
    mvwaddstr_trunc(dlg, dlg_h - 2, 2,
                    multi_footer_shortcuts(ctx->is_url_list, search_active),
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
    CsListMatch *view_matches = calloc((size_t)count, sizeof(CsListMatch));
    if (!selected_items || !view_matches) {
        free(selected_items);
        free(view_matches);
        free(dialog_mime_type);
        delwin(dlg);
        g_cursor = saved_main_cursor;
        g_offset = saved_main_offset;
        g_main_cursor_visible = previous_main_cursor_visible;
        redraw(stdscr);
        return 0;
    }

    int view_count = 0;
    int search_active = 0;
    CsSearchInput search_input;
    memset(&search_input, 0, sizeof(search_input));
    int search_restore_valid = 0;
    int search_restore_cursor = 0;
    int search_restore_offset = 0;
    int search_restore_orig_idx = -1;

    multi_rebuild_view(items, count, is_url_list,
                       search_active, &search_input,
                       view_matches, &view_count);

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
    detail_debounce_reset(&detail_cursor, 0);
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
    resize_context.view_matches = view_matches;
    resize_context.view_count = &view_count;
    resize_context.search_active = &search_active;
    resize_context.search_input = &search_input;
    resize_context.cursor = &cursor;
    resize_context.offset = &offset;
    resize_context.dialog_clip_type = dialog_clip_type;
    resize_context.dialog_mime_type = dialog_mime_type;

#define MULTI_PAGE_SIZE() (list_rows > 1 ? list_rows : 1)
#define MULTI_SELECTED_COUNT() multi_sel_count(selected_items, count)
#define MULTI_CLEAR_SELECTION() multi_sel_clear(selected_items, count, &sel_mode, &sel_anchor, &sel_pivot)
#define MULTI_SEARCH_READY() (!search_active || search_input.query[0] != '\0')
#define MULTI_CUR_ORIG() ((view_count > 0 && cursor >= 0 && cursor < view_count) ? view_matches[cursor].index : -1)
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
        if (view_count > 0) {                                                 \
            int _target = (target_);                                          \
            if (_target < 0) _target = 0;                                     \
            if (_target >= view_count) _target = view_count - 1;              \
            int _anchor = (sel_mode == SEL_RANGE) ? sel_anchor : cursor;      \
            cursor = _target;                                                 \
            sel_anchor = _anchor;                                             \
            sel_pivot = cursor;                                               \
            multi_sel_range_extend_view(selected_items, count,                \
                                        view_matches, view_count,             \
                                        sel_anchor, sel_pivot, &sel_mode);    \
        }                                                                     \
    } while (0)
#define MULTI_ON_QUERY_CHANGED() do {                                         \
        MULTI_CLEAR_SELECTION();                                              \
        multi_rebuild_view(items, count, is_url_list,                         \
                           search_active, &search_input,                      \
                           view_matches, &view_count);                        \
        cursor = 0;                                                           \
        offset = 0;                                                           \
        detail_debounce_reset(&detail_cursor, MULTI_CUR_ORIG());              \
        expiry_cursor = -1;                                                   \
        cursor_expires_at = 0;                                                \
    } while (0)
#define MULTI_START_SEARCH() do {                                             \
        if (!search_active) {                                                 \
            search_restore_valid = 1;                                         \
            search_restore_cursor = cursor;                                   \
            search_restore_offset = offset;                                   \
            search_restore_orig_idx = MULTI_CUR_ORIG();                       \
        }                                                                     \
        search_active = 1;                                                    \
        cs_search_input_reset(&search_input, is_url_list ? "url:" : NULL);    \
        MULTI_ON_QUERY_CHANGED();                                             \
        marquee_note_activity(&footer_marquee);                               \
    } while (0)
#define MULTI_CLEAR_SEARCH() do {                                             \
        search_active = 0;                                                    \
        cs_search_input_reset(&search_input, NULL);                           \
        MULTI_CLEAR_SELECTION();                                              \
        multi_rebuild_view(items, count, is_url_list,                         \
                           search_active, &search_input,                      \
                           view_matches, &view_count);                        \
        if (search_restore_valid && view_count > 0) {                         \
            int _rc = (search_restore_orig_idx >= 0 &&                        \
                       search_restore_orig_idx < view_count)                  \
                ? search_restore_orig_idx : search_restore_cursor;            \
            if (_rc < 0) _rc = 0;                                             \
            if (_rc >= view_count) _rc = view_count - 1;                      \
            cursor = _rc;                                                     \
            offset = search_restore_offset;                                   \
            if (offset < 0) offset = 0;                                       \
            if (offset > cursor) offset = cursor;                             \
        } else {                                                              \
            cursor = 0;                                                       \
            offset = 0;                                                       \
        }                                                                     \
        search_restore_valid = 0;                                             \
        search_restore_cursor = 0;                                            \
        search_restore_offset = 0;                                            \
        search_restore_orig_idx = -1;                                         \
        detail_debounce_reset(&detail_cursor, MULTI_CUR_ORIG());              \
        expiry_cursor = -1;                                                   \
        cursor_expires_at = 0;                                                \
        marquee_note_activity(&footer_marquee);                               \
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
        if (view_count <= 0) {
            cursor = 0;
            offset = 0;
        } else {
            if (cursor < 0) cursor = 0;
            if (cursor >= view_count) cursor = view_count - 1;
            if (offset < 0) offset = 0;
            int max_offset = view_count - list_rows;
            if (max_offset < 0) max_offset = 0;

            if (cursor < offset) offset = cursor;
            if (cursor >= offset + list_rows) offset = cursor - list_rows + 1;

            /* Same viewport correction used by the main list: if the MULTI dialog
               grows, pull the first visible row up instead of leaving blank rows. */
            if (offset > max_offset) offset = max_offset;
            if (offset < 0) offset = 0;
        }

        werase(dlg);

        multi_dialog_draw_header(dlg, dlg_w, title,
                                 search_active, &search_input,
                                 view_count, count,
                                 search_active && multi_cursor_visible);

        int selected_count = MULTI_SELECTED_COUNT();

        multi_dialog_draw_rows(dlg, list_y, list_rows, dlg_w,
                               items, count, is_url_list,
                               selected_items,
                               view_matches, view_count,
                               cursor, offset, multi_cursor_visible,
                               search_active, &search_input);

        draw_multi_preview_bar(dlg, dlg_h - 3, dlg_w, clip_id,
                               dialog_clip_type, dialog_mime_type,
                               items, count, is_url_list);

        int64_t now_ms = monotonic_ms();
        int local_status_visible = local_status[0] &&
                                   now_ms < local_status_time + 3000;
        if (local_status[0] && !local_status_visible)
            MULTI_CLEAR_STATUS();

        int cur_orig = MULTI_SEARCH_READY() ? MULTI_CUR_ORIG() : -1;
        if (detail_count_snapshot != count) {
            detail_count_snapshot = count;
            detail_debounce_reset(&detail_cursor, cur_orig);
            expiry_cursor = -1;
            cursor_expires_at = 0;
        }

        int detail_cursor_index = (int)detail_debounce_update(
            &detail_cursor, cur_orig, now_ms);
        int detail_stabilizing = detail_cursor.displayed_value != cur_orig;

        /* As soon as MULTI navigation begins, hide the expiry belonging to
           the previous URL. Query and display the new URL only after the
           cursor has remained stable for CS_DETAIL_STABILIZE_MS. */
        if (detail_stabilizing || cur_orig < 0) {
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
        } else if (view_count > 0) {
            right_width = draw_position_right(dlg, dlg_h - 2, dlg_w - 1,
                                              cursor, view_count);
        }

        int shortcut_width = dlg_w - 4 - right_width;
        if (right_width > 0 && shortcut_width > 0) shortcut_width--;
        if (shortcut_width < 0) shortcut_width = 0;

        /* The right-hand content uses its own color pair. Restore the common
           footer pair before writing shortcuts so a temporary message never
           removes the navigation hints from the light-gray bar. */
        wattron(dlg, COLOR_PAIR(CP_STATUS));
        draw_marquee(dlg, dlg_h - 2, 2, shortcut_width,
                      multi_footer_shortcuts(is_url_list, search_active),
                      &footer_marquee);
        wattroff(dlg, COLOR_PAIR(CP_STATUS));

        {
            int move_y = list_y + (view_count > 0 ? (cursor - offset) : 0);
            if (move_y < list_y) move_y = list_y;
            if (move_y >= list_y + list_rows) move_y = list_y + list_rows - 1;
            int move_x = 17 < dlg_w - 1 ? 17 : 1;
            wmove(dlg, move_y, move_x);
        }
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
            CsHelpContext help_ctx;
            if (search_active) {
                help_ctx = is_url_list ? CS_HELP_MULTI_URL_SEARCH
                                       : CS_HELP_MULTI_FILES_SEARCH;
            } else {
                help_ctx = is_url_list ? CS_HELP_MULTI_URL
                                       : CS_HELP_MULTI_FILES;
            }

            CsHelpResult help_result = dialog_show_help(help_ctx, &help_offset);

            if (help_result == CS_HELP_RESULT_RESIZE) {
                if (!multi_dialog_resize_window_deferred(&dlg,
                                                         &dlg_h, &dlg_w,
                                                         &dy, &dx,
                                                         &list_rows)) {
                    done = 1;
                    continue;
                }

                int resized_max_offset = view_count - list_rows;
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

        if (search_active) {
            int handled = 1;
            switch (ch) {
                case 27: {
                    nodelay(dlg, TRUE);
                    int nx = wgetch(dlg);
                    nodelay(dlg, FALSE);
                    wtimeout(dlg, CS_REFRESH_MS);

                    if (nx == ERR) {
                        if (MULTI_SELECTED_COUNT() > 0) {
                            MULTI_CLEAR_SELECTION();
                        } else {
                            MULTI_CLEAR_SEARCH();
                        }
                    } else if (nx == 'b' || nx == 'B') {
                        cs_search_input_move_word_left(&search_input);
                    } else if (nx == 'f' || nx == 'F') {
                        cs_search_input_move_word_right(&search_input);
                    } else if (nx == 'd' || nx == 'D') {
                        if (cs_search_input_delete_word_forward(&search_input))
                            MULTI_ON_QUERY_CHANGED();
                    } else if (nx == KEY_BACKSPACE || nx == 127 || nx == 8) {
                        if (cs_search_input_delete_word_backward(&search_input))
                            MULTI_ON_QUERY_CHANGED();
                    }
                    break;
                }

                case KEY_EXIT:
                    MULTI_CLEAR_SEARCH();
                    break;

                case KEY_LEFT:
                case 2:
                    cs_search_input_move_left(&search_input);
                    break;

                case KEY_RIGHT:
                case 6:
                    cs_search_input_move_right(&search_input);
                    break;

                case 1:
                    cs_search_input_move_bol(&search_input);
                    break;

                case 5:
                    cs_search_input_move_eol(&search_input);
                    break;

                case KEY_BACKSPACE:
                case 127:
                case 8:
                    if (cs_search_input_backspace(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 4:
                    if (cs_search_input_delete_forward(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 23:
                    if (cs_search_input_delete_word_backward(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 11:
                    if (cs_search_input_kill_eol(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 21:
                    if (cs_search_input_kill_bol(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 25:
                    if (cs_search_input_yank(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                case 20:
                    if (cs_search_input_transpose(&search_input))
                        MULTI_ON_QUERY_CHANGED();
                    break;

                /* Pass shared navigation, actions, resize, mouse, and help
                   down to the common MULTI switch below. */
                case KEY_RESIZE:
                case CS_KEY_HELP:
                case KEY_UP:
                case 16:
                case KEY_DOWN:
                case 14:
                case KEY_SR:
                case KEY_SF:
                case KEY_PPAGE:
                case KEY_NPAGE:
                case KEY_SPREVIOUS:
                case KEY_SNEXT:
                case KEY_HOME:
                case KEY_END:
                case KEY_SHOME:
                case KEY_SEND:
                case KEY_MOUSE:
                case '\n':
                case '\r':
                case KEY_ENTER:
                case KEY_DC:
                case 7:
                case 18:
                    handled = 0;
                    break;

                default:
                    if (cs_search_input_insert(&search_input, ch))
                        MULTI_ON_QUERY_CHANGED();
                    break;
            }

            if (handled)
                continue;
            if (ch != KEY_RESIZE && ch != CS_KEY_HELP && !MULTI_SEARCH_READY())
                continue;
        }

        switch (ch) {
            case '/':
                MULTI_START_SEARCH();
                break;

            case KEY_RESIZE:
                if (!multi_dialog_resize_window(&dlg, &dlg_h, &dlg_w,
                                                &dy, &dx, &list_rows)) {
                    done = 1;
                    break;
                }

                {
                    int max_offset = view_count - list_rows;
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
                if (cursor + 1 < view_count) cursor++;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_SR:
                if (cursor > 0)
                    MULTI_EXTEND_RANGE(cursor - 1);
                break;

            case KEY_SF:
                if (cursor + 1 < view_count)
                    MULTI_EXTEND_RANGE(cursor + 1);
                break;

            case KEY_PPAGE:
                cursor -= MULTI_PAGE_SIZE();
                if (cursor < 0) cursor = 0;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_NPAGE:
                cursor += MULTI_PAGE_SIZE();
                if (cursor >= view_count) cursor = view_count > 0 ? view_count - 1 : 0;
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
                cursor = view_count > 0 ? view_count - 1 : 0;
                MULTI_CLEAR_SELECTION();
                break;

            case KEY_SHOME:
                MULTI_EXTEND_RANGE(0);
                offset = 0;
                break;

            case KEY_SEND:
                if (view_count > 0)
                    MULTI_EXTEND_RANGE(view_count - 1);
                break;

            case KEY_MOUSE:
                {
                    MEVENT event;
                    if (getmouse(&event) != OK) break;
                    if (view_count <= 0) break;

#if NCURSES_MOUSE_VERSION > 1
                    if (event.bstate & BUTTON4_PRESSED) {
                        if (cursor > 0) cursor--;
                        else if (offset > 0) offset--;
                        break;
                    }

                    if (event.bstate & BUTTON5_PRESSED) {
                        if (cursor + 1 < view_count) cursor++;
                        break;
                    }
#endif

                    if (!(event.bstate & BUTTON1_PRESSED)) break;

                    int rel_y = event.y - dy;
                    int rel_x = event.x - dx;
                    if (rel_y < list_y || rel_y >= list_y + list_rows) break;
                    if (rel_x < 2 || rel_x >= dlg_w - 2) break;

                    int target = offset + (rel_y - list_y);
                    if (target < 0 || target >= view_count) break;

                    if (event.bstate & BUTTON_CTRL) {
                        cursor = target;
                        multi_sel_toggle_view(selected_items, count,
                                              view_matches[target].index, target,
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
                {
                    int orig_idx = MULTI_CUR_ORIG();
                    if (orig_idx >= 0 && orig_idx < count) {
                        int requested = MULTI_SELECTED_COUNT();
                        if (requested <= 0) requested = 1;

                        int opened = 0;
                        int rc = multi_open_items(items, count, selected_items,
                                                  orig_idx, is_url_list,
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
                }
                break;

            case '\n':
            case '\r':
            case KEY_ENTER:
                {
                    int orig_idx = MULTI_CUR_ORIG();
                    int selected_count_before_copy = MULTI_SELECTED_COUNT();
                    if (selected_count_before_copy == 0 && (orig_idx < 0 || orig_idx >= count))
                        break;

                    int copied_count = 0;
                    int missing_count = 0;
                    int64_t old_latest_id = db_get_latest_clip_id();

                    int copied_ok = is_url_list
                        ? multi_copy_urls_to_clipboard(items, count, selected_items,
                                                       orig_idx, &copied_count)
                        : multi_copy_paths_to_clipboard(items, count, selected_items,
                                                        orig_idx, &copied_count,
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
                {
                    int orig_idx = MULTI_CUR_ORIG();
                    int selected_count = MULTI_SELECTED_COUNT();
                    if (selected_count == 0 && (orig_idx < 0 || orig_idx >= count))
                        break;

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
                        if (db_multi_entry_is_pinned(items[orig_idx], is_url_list)) {
                            MULTI_SET_STATUS("This item is pinned. Unpin it first.");
                            break;
                        }
                        confirmed = confirm_delete_multi_path(cursor, items[orig_idx],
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
                                if (search_restore_valid) {
                                    if (i < search_restore_orig_idx)
                                        search_restore_orig_idx--;
                                    else if (i == search_restore_orig_idx)
                                        search_restore_orig_idx = -1;
                                }
                                multi_sel_remove_index(selected_items, &count, i,
                                                       &sel_mode, &sel_anchor, &sel_pivot);
                                cs_remove_path_from_list(items, &count, i);
                            }
                        }
                    } else {
                        if (search_restore_valid) {
                            if (orig_idx < search_restore_orig_idx)
                                search_restore_orig_idx--;
                            else if (orig_idx == search_restore_orig_idx)
                                search_restore_orig_idx = -1;
                        }
                        multi_sel_remove_index(selected_items, &count, orig_idx,
                                               &sel_mode, &sel_anchor, &sel_pivot);
                        cs_remove_path_from_list(items, &count, orig_idx);
                    }

                    multi_rebuild_view(items, count, is_url_list,
                                       search_active, &search_input,
                                       view_matches, &view_count);

                    int update_ok = is_url_list
                        ? db_update_url_clip_items(clip_id, items, count)
                        : db_update_file_clip_paths(clip_id, items, count);

                    if (update_ok) {
                        changed = 1;
                        dialog_clip_type = db_get_type(clip_id);
                        free(dialog_mime_type);
                        dialog_mime_type = db_get_mime_type_alloc(clip_id);
                        resize_context.dialog_clip_type = dialog_clip_type;
                        resize_context.dialog_mime_type = dialog_mime_type;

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

                    if (cursor >= view_count) cursor = view_count - 1;
                    if (cursor < 0) cursor = 0;
                }
                break;

            case 7: /* Ctrl-G */
                if (!is_url_list) {
                    MULTI_SET_STATUS("Sharing is not available for FILE/FOLDER MULTI items.");
                    break;
                }

                {
                    int orig_idx = MULTI_CUR_ORIG();
                    if (orig_idx >= 0 && orig_idx < count) {
                        CsShareReply reply;
                        memset(&reply, 0, sizeof(reply));

                        if (MULTI_SELECTED_COUNT() > 0)
                            MULTI_CLEAR_SELECTION();

                        if (!send_inline_url_request(CS_SHARE_OP_GENERATE_INLINE,
                                                     items[orig_idx], &reply)) {
                            MULTI_SET_STATUS("Background service unavailable. Is the daemon running?");
                        } else if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
                            MULTI_SET_STATUS("Shortening this URL in background...");
                        } else if (reply.message[0]) {
                            MULTI_SET_STATUS("%s", reply.message);
                        } else {
                            MULTI_SET_STATUS("Share request was rejected.");
                        }
                    }
                }
                break;

            case 18: /* Ctrl-R */
                if (!is_url_list) {
                    MULTI_SET_STATUS("QR codes are not available for FILE/FOLDER MULTI items.");
                    break;
                }

                {
                    int orig_idx = MULTI_CUR_ORIG();
                    if (orig_idx >= 0 && orig_idx < count) {
                        CsShareReply reply;
                        memset(&reply, 0, sizeof(reply));

                        if (MULTI_SELECTED_COUNT() > 0)
                            MULTI_CLEAR_SELECTION();

                        if (!send_inline_url_request(CS_SHARE_OP_QR_INLINE, items[orig_idx], &reply)) {
                            MULTI_SET_STATUS("Background service unavailable. Is the daemon running?");
                        } else if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
                            MULTI_SET_STATUS("Generating SVG QR code for this URL...");
                        } else if (reply.message[0]) {
                            MULTI_SET_STATUS("%s", reply.message);
                        } else {
                            MULTI_SET_STATUS("QR request was rejected.");
                        }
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
#undef MULTI_SEARCH_READY
#undef MULTI_CUR_ORIG
#undef MULTI_SET_STATUS
#undef MULTI_CLEAR_STATUS
#undef MULTI_EXTEND_RANGE
#undef MULTI_ON_QUERY_CHANGED
#undef MULTI_START_SEARCH
#undef MULTI_CLEAR_SEARCH

    free(view_matches);
    free(selected_items);
    free(dialog_mime_type);
    delwin(dlg);
    g_cursor = saved_main_cursor;
    g_offset = saved_main_offset;
    g_main_cursor_visible = previous_main_cursor_visible;
    redraw(stdscr);
    return copied_to_new_entry ? 2 : changed;
}

static char **cs_url_list_from_text_alloc(const char *text, int *out_count) {
    return cs_ops_url_list_from_text_alloc(text, out_count);
}

static void cs_free_string_list(char **items, int count) {
    cs_ops_free_string_list(items, count);
}

static char *db_write_image_to_temp_file_alloc(int64_t id, const char *mime_type) {
    return cs_ops_write_image_to_temp_file_alloc(&g_core, id, mime_type);
}

static char *cs_write_text_to_temp_file_alloc(int64_t id, const char *text) {
    return cs_ops_write_text_to_temp_file_alloc(id, text);
}

static char *cs_read_text_file_alloc(const char *path, size_t max_bytes) {
    return cs_ops_read_text_file_alloc(path, max_bytes);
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


static int cs_spawn_xdg_open(const char *target) {
    return cs_ops_spawn_xdg_open(target);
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

    int64_t edited_id = clip->id;
    int new_type = CS_TYPE_TEXT;
    char status[CS_SHARE_MESSAGE_LEN] = {0};
    CsEditResult er = cs_ops_save_edited_text(&g_core, edited_id,
                                              original, edited,
                                              &new_type,
                                              status, sizeof(status));
    free(edited);
    free(original);

    if (er == CS_EDIT_ERR_INVALID) {
        if (status[0]) {
            char padded[CS_SHARE_MESSAGE_LEN];
            snprintf(padded, sizeof(padded), " %s ", status);
            set_status_msg(padded);
        }
        return 0;
    }
    if (er == CS_EDIT_NO_CHANGE) {
        if (status[0]) {
            char padded[CS_SHARE_MESSAGE_LEN];
            snprintf(padded, sizeof(padded), " %s ", status);
            set_status_msg(padded);
        }
        return 1;
    }

    clips_load();
    int still_visible = focus_clip_id_after_load(edited_id);

    if (er == CS_EDIT_SAVED_NO_CLIPBOARD) {
        set_status_msg(" Item updated, but the active clipboard could not be refreshed. ");
    } else if (!still_visible && g_search_query[0]) {
        set_status_msg(" Item updated; it no longer matches the search. ");
    } else if (status[0]) {
        char padded[CS_SHARE_MESSAGE_LEN];
        snprintf(padded, sizeof(padded), " %s ", status);
        set_status_msg(padded);
    }

    return 1;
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
        int added = cs_open_plan_add_clip(&plan, &g_core, &g_clips[i]);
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

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    int opened_all = cs_open_plan_run(&plan, &g_core, status, sizeof(status));
    cs_open_plan_free(&plan);
    if (status[0]) {
        char padded[CS_SHARE_MESSAGE_LEN];
        snprintf(padded, sizeof(padded), " %s ", status);
        set_status_msg(padded);
    }

    if (opened_all)
        clear_selection();
    return opened_all;
}

int action_copy(void) {
    if (g_nclips == 0) return 0;
    int n = sel_count();

    int cap = n > 1 ? n : 1;
    Clip *batch = calloc((size_t)cap, sizeof(Clip));
    if (!batch) return 0;

    int count = 0;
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
        for (int i = 0; i < g_nclips; i++) {
            if (g_clips[i].id == target_id) {
                batch[count++] = g_clips[i];
                break;
            }
        }
    } else if (g_sel_mode == SEL_RANGE) {
        int lo = g_sel_anchor < g_sel_pivot ? g_sel_anchor : g_sel_pivot;
        int hi = g_sel_anchor < g_sel_pivot ? g_sel_pivot  : g_sel_anchor;
        for (int i = lo; i <= hi && count < n; i++)
            batch[count++] = g_clips[i];
    } else {
        for (int i = 0; i < g_num_selected && count < n; i++) {
            for (int j = 0; j < g_nclips; j++) {
                if (g_clips[j].id == g_selected_ids[i]) {
                    batch[count++] = g_clips[j];
                    break;
                }
            }
        }
    }

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    int ok = cs_ops_copy_clips(&g_core, batch, count, status, sizeof(status));
    free(batch);

    if (status[0]) {
        char padded[CS_SHARE_MESSAGE_LEN];
        snprintf(padded, sizeof(padded), " %s ", status);
        set_status_msg(padded);
    }
    if (!ok)
        clear_selection();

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


