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
 * clipstar-internal.h
 *
 * Private declarations shared only by the clipstar TUI implementation.
 */

#ifndef CLIPSTAR_INTERNAL_H
#define CLIPSTAR_INTERNAL_H

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "clipstar.h"
#include "clipstar-core.h"
#include "clipstar-ops.h"
#include "clipstar-ipc.h"
#include "common.h"

#include <ncurses.h>
#include <sqlite3.h>

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <locale.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wordexp.h>

#define CS_REFRESH_MS   100
#define CS_KEY_HELP      31
#define CS_KEY_ABOUT    'a'

#define CP_NORMAL    1
#define CP_SELECTED  2
#define CP_HEADER    3
#define CP_STATUS    4
#define CP_TYPE_TXT  5
#define CP_TYPE_IMG  6
#define CP_TYPE_FILE 7
#define CP_BORDER    8
#define CP_DIM       9
#define CP_TYPE_FOLDER 10
#define CP_TYPE_URL  11
#define CP_TYPE_MULTI 15
#define CP_ERROR     12
#define CP_CURRENT   13
#define CP_CURRENT_SEL 14
#define CP_SELECTION_MSG 16
#define CP_SEARCH_HEADER 17
#define CP_EXPIRY        18
#define CP_FOOTER_ERROR     19
#define CP_FOOTER_SELECTION 20
#define CP_FOOTER_EXPIRY    21

#define CS_MARQUEE_TEXT_MAX        1024
#define CS_MARQUEE_START_PAUSE_MS  1500
#define CS_MARQUEE_STEP_MS          180
#define CS_MARQUEE_END_PAUSE_MS    1200
#define CS_DETAIL_STABILIZE_MS       250

typedef enum { SEL_NONE, SEL_RANGE, SEL_MANUAL } SelMode;

typedef enum {
    CS_MARQUEE_START_PAUSE = 0,
    CS_MARQUEE_SCROLLING,
    CS_MARQUEE_END_PAUSE
} CsMarqueePhase;

typedef struct {
    char text[CS_MARQUEE_TEXT_MAX];
    int viewport_width;
    int offset;
    CsMarqueePhase phase;
    int64_t phase_started_ms;
    int64_t last_step_ms;
} CsMarqueeState;

typedef enum {
    CS_HELP_MAIN = 0,
    CS_HELP_SEARCH,
    CS_HELP_MULTI_URL,
    CS_HELP_MULTI_FILES,
    CS_HELP_MULTI_URL_SEARCH,
    CS_HELP_MULTI_FILES_SEARCH
} CsHelpContext;

typedef struct {
    char          query[CS_SEARCH_MAX];
    int           len;
    int           pos;
    int           view_start_byte;
    char          kill_buf[CS_SEARCH_MAX];
    unsigned char mb_buf[4];
    int           mb_len;
    mbstate_t     mb_st;
} CsSearchInput;

typedef enum {
    CS_HELP_RESULT_CLOSED = 0,
    CS_HELP_RESULT_RESIZE
} CsHelpResult;

typedef int (*CsDialogResizeHandler)(void *userdata);

typedef struct {
    int64_t pending_value;
    int64_t displayed_value;
    int64_t changed_at_ms;
} CsDetailDebounce;

typedef struct {
    int64_t focused_id;
    int64_t stable_since_ms;
} CsExpiryFocus;

extern CsCore   g_core;
extern sqlite3 *g_db;
extern Clip    *g_clips;
extern int      g_nclips;
extern int      g_total_clips;
extern int      g_cursor;
extern int      g_offset;
extern int      g_main_cursor_visible;
extern int64_t  g_last_click_time;
extern int      g_last_click_index;
extern int      g_search_active;
extern int      g_fts_ready;
extern int      g_first_load;
extern int64_t  g_newest_clip_id;
extern int64_t  g_multi_copy_old_latest_id;
extern int64_t  g_focus_after_reload_id;
extern int64_t  g_share_seen_event;
extern int      g_share_completion_pending;
extern int      g_share_completion_success;
extern int64_t  g_share_completion_clip_id;
extern int64_t  g_share_completion_deadline_ms;
extern char     g_share_completion_message[CS_SHARE_MESSAGE_LEN];
extern int      g_search_restore_valid;
extern int      g_search_restore_cursor;
extern int      g_search_restore_offset;
extern int64_t  g_search_restore_id;
extern int      g_search_query_changed;
extern SelMode  g_sel_mode;
extern int      g_sel_anchor;
extern int      g_sel_pivot;
extern int64_t  g_selected_ids[CS_MAX_HISTORY];
extern int      g_num_selected;
extern char     g_status_msg[CS_SHARE_MESSAGE_LEN];
extern int64_t  g_status_msg_time;
extern char     g_search_query[CS_SEARCH_MAX];
extern int      g_search_len;
extern int      g_search_pos;
extern int      g_search_view_start_byte;
extern char     g_kill_buf[CS_SEARCH_MAX];
extern CsMarqueeState g_footer_marquee;
extern CsDetailDebounce g_normal_detail;
extern CsDetailDebounce g_search_detail;
extern CsExpiryFocus g_normal_expiry;
extern CsExpiryFocus g_search_expiry;

int sel_is_selected_idx(int i);
int sel_count(void);
void clear_selection(void);
void sel_range_extend(int anchor, int pivot);
void toggle_selected(int64_t id);
int64_t monotonic_ms(void);
void detail_debounce_reset(CsDetailDebounce *state, int64_t value);
void expiry_focus_reset(CsExpiryFocus *state, int64_t focused_id);
int64_t detail_debounce_update(CsDetailDebounce *state, int64_t current_value, int64_t now_ms);
void marquee_reset(CsMarqueeState *state);
void marquee_note_activity(CsMarqueeState *state);
void set_status_msg(const char *msg);
int fts_sync(void);
int clips_load(void);
int clips_load_force(void);
int db_delete(int64_t id);
int count_unpinned_clips(void);
int db_count_pinned_clips(void);
int selected_contains_pinned(void);
int db_get_type(int64_t id);
int64_t db_get_latest_clip_id(void);
int focus_clip_id_after_load(int64_t id);
void focus_new_clip_after_daemon_capture(int64_t old_latest_id);
char* db_get_text(int64_t id);
int cs_text_is_only_whitespace(const char *text);
int db_update_text_clip(int64_t id, const char *text);
void db_clear_edited_text_guard(void);
int db_set_edited_text_guard(int64_t id, const char *text);
char* db_get_mime_type_alloc(int64_t id);
int64_t db_get_generated_url_expires_at(const char *url);
void db_set_opened_paths_guard(const char *const *paths, int count);
void db_set_opened_path_guard(const char *path);
void db_clear_multi_url_guard(void);
void db_set_multi_url_guard(const char *text);
int clipboard_pipe(const void *buf, int nbytes, const char *use_mime, const char *wayland_display, const char *x_display);
int cs_is_file_payload_header_line(const char *line);
int clipboard_set(int64_t id, int type, const char *mime_type);
int64_t sync_system_clipboard_with_previous_active(void);
int64_t sync_clipboard_if_active_was_deleted(int64_t active_before);
int clips_reload_and_focus_restored_active(void);
int clip_is_multi_url(const Clip *c);
int clip_has_missing_path(const Clip *c);
int clip_all_paths_missing(const Clip *c);
int display_color_for_clip(const Clip *c);
int clip_index_by_id(int64_t id);
int main_expiry_index(int64_t now_ms);
int main_detail_index(void);
void mvwaddstr_trunc(WINDOW *win, int y, int x, const char *str, int width);
void mvwaddstr_trunc_highlight(WINDOW *win, int y, int x,
                               const char *str, int width,
                               attr_t base_attr,
                               const int *match_pos, const int *match_len,
                               int match_count);
void draw_search_input_bar(WINDOW *win, int y, int x, int width,
                           const char *prefix,
                           const char *query, int len, int pos,
                           int *view_start_byte,
                           int show_cursor, int color_pair);
void draw_marquee(WINDOW *win, int row, int x, int width, const char *text, CsMarqueeState *state);
int draw_message_right(WINDOW *win, int row, int cols, int max_width, const char *msg);
int footer_message_max_width(int available_width);
int draw_selection_count_right(WINDOW *win, int row, int cols, int count);
int draw_expiry_right(WINDOW *win, int row, int cols, int64_t expires_at);
int draw_position_right(WINDOW *win, int row, int cols, int cursor, int count);
void redraw_deferred(WINDOW *win);
void redraw(WINDOW *win);
int dialog_confirm_embedded(const char *title, const char *line1, const char *line2,
                            int default_focus,
                            CsDialogResizeHandler resize_handler,
                            void *resize_userdata);
CsHelpResult dialog_show_help(CsHelpContext context, int *saved_offset);
CsHelpResult dialog_show_about(int *saved_offset);
int confirm_delete_all(void);
void init_colors(void);
void cs_search_input_reset(CsSearchInput *si, const char *initial_text);
int  cs_search_input_insert(CsSearchInput *si, int ch);
void cs_search_input_move_bol(CsSearchInput *si);
void cs_search_input_move_eol(CsSearchInput *si);
void cs_search_input_move_left(CsSearchInput *si);
void cs_search_input_move_right(CsSearchInput *si);
void cs_search_input_move_word_left(CsSearchInput *si);
void cs_search_input_move_word_right(CsSearchInput *si);
int  cs_search_input_backspace(CsSearchInput *si);
int  cs_search_input_delete_forward(CsSearchInput *si);
int  cs_search_input_delete_word_backward(CsSearchInput *si);
int  cs_search_input_delete_word_forward(CsSearchInput *si);
int  cs_search_input_kill_eol(CsSearchInput *si);
int  cs_search_input_kill_bol(CsSearchInput *si);
int  cs_search_input_yank(CsSearchInput *si);
int  cs_search_input_transpose(CsSearchInput *si);
void search_clear(void);
void search_start(void);
int search_results_ready(void);
void search_insert(int ch);
void search_move_bol(void);
void search_move_eol(void);
void search_move_left(void);
void search_move_right(void);
void search_move_word_left(void);
void search_move_word_right(void);
void search_backspace(void);
void search_delete_forward(void);
void search_delete_word_backward(void);
void search_delete_word_forward(void);
void search_kill_eol(void);
void search_kill_bol(void);
void search_yank(void);
void search_transpose(void);
void action_toggle_pin(void);
void action_delete(void);
void db_touch_clip(int64_t id);
int check_files_exist(const char *text);
void cs_free_path_list(char **paths, int count);
int cs_path_type_from_path(const char *path);
int action_open_current(void);
int action_copy(void);
void handle_mouse_event(void);
void share_initialize_state(void);
int share_take_result_message(char *buf, size_t buf_size, int *success_out, int64_t *clip_id_out);
void share_queue_completion(int success, int64_t clip_id, const char *message);
void share_apply_pending_completion(void);
void share_poll_result(void);
int send_inline_url_request(CsShareOperation operation, const char *url, CsShareReply *reply);
void action_share_current(void);
void action_generate_qr_current(void);
int run_tui(int argc, char *argv[]);

char *cs_trim_file_line(char *line);
char *cs_file_line_to_path_alloc(const char *line);
char *build_gnome_file_payload(const char *raw_text, size_t *out_len);
char **cs_file_paths_from_payload_alloc(const char *text, int *out_count);
const char *type_label(int type);
const char *display_label_for_clip(const Clip *c);
const char *multi_footer_shortcuts(int is_url_list, int search_active);

#endif
