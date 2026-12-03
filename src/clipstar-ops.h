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
 * clipstar-ops.h
 *
 * UI-agnostic domain operations shared by the ncurses TUI and GTK4 GUI:
 * path/URL payload parsing, missing-path stats, MULTI DB editing and pin
 * protection, multi-selection copy compatibility rules, TEXT edit commit,
 * temporary file I/O, and xdg-open execution plans.
 */

#ifndef CLIPSTAR_OPS_H
#define CLIPSTAR_OPS_H

#include "clipstar-core.h"

#include <stddef.h>
#include <stdint.h>

/* Path & URL list helpers */
int    cs_ops_check_files_exist(const char *text);
char  *cs_ops_first_file_path_from_payload_alloc(const char *text);
int    cs_ops_count_file_paths_in_payload(const char *text);
char **cs_ops_file_paths_from_payload_alloc(const char *text, int *out_count);
char **cs_ops_url_list_from_text_alloc(const char *text, int *out_count);
void   cs_ops_free_string_list(char **items, int count);
void   cs_ops_remove_string_from_list(char **items, int *count, int idx);
int    cs_ops_path_type_from_path(const char *path);
int    cs_ops_clip_path_stats(CsCore *core, const Clip *c,
                              int *out_valid, int *out_missing);
int    cs_ops_clip_has_missing_path(CsCore *core, const Clip *c);
int    cs_ops_clip_all_paths_missing(CsCore *core, const Clip *c);
int    cs_ops_multi_paths_count_valid(char **paths, int count);
int    cs_ops_multi_paths_count_missing(char **paths, int count);
int    cs_ops_multi_paths_all_missing(char **paths, int count);

/* Pin protection & MULTI database mutations */
int cs_ops_multi_entry_is_pinned(CsCore *core, const char *item, int is_url_list);
int cs_ops_multi_selection_contains_pinned(CsCore *core, char **items, int count,
                                           const int *selected, int is_url_list);
int cs_ops_update_file_clip_paths(CsCore *core, int64_t clip_id,
                                  char **paths, int count);
int cs_ops_update_url_clip_items(CsCore *core, int64_t clip_id,
                                 char **urls, int count);

/* Copy operations */
int cs_ops_copy_multi_clip_valid_paths(CsCore *core, int64_t clip_id,
                                       int *out_valid, int *out_missing);
int cs_ops_copy_multi_paths(CsCore *core, char **paths, int count,
                            const int *selected, int cursor,
                            int *out_copied_count, int *out_missing_count);
int cs_ops_copy_multi_urls(CsCore *core, char **urls, int count,
                           const int *selected, int cursor,
                           int *out_copied_count);
int cs_ops_copy_clips(CsCore *core, const Clip *clips, int count,
                      char *status_out, size_t status_sz);

/* Text editing commit (validates, auto-converts URL/URL MULTI, syncs active clipboard) */
typedef enum {
    CS_EDIT_ERR_INVALID = 0,
    CS_EDIT_NO_CHANGE   = 1,
    CS_EDIT_SAVED       = 2,
    CS_EDIT_SAVED_NO_CLIPBOARD = 3
} CsEditResult;

CsEditResult cs_ops_save_edited_text(CsCore *core, int64_t clip_id,
                                     const char *original, const char *edited,
                                     int *out_new_type,
                                     char *status_out, size_t status_sz);

/* Temp file & xdg-open helpers */
char *cs_ops_write_image_to_temp_file_alloc(CsCore *core, int64_t id,
                                            const char *mime_type);
char *cs_ops_write_text_to_temp_file_alloc(int64_t id, const char *text);
char *cs_ops_read_text_file_alloc(const char *path, size_t max_bytes);
int   cs_ops_spawn_xdg_open(const char *target);

/* Multi-item open helpers */
int cs_ops_multi_open_items(CsCore *core, char **items, int count,
                            const int *selected, int cursor,
                            int is_url_list, int *out_opened);

typedef struct {
    char *target;
    int   is_temp;
    int   is_path;
    int   remove_temp;
} CsOpenTarget;

typedef struct {
    CsOpenTarget *items;
    int           count;
    int           capacity;
} CsOpenPlan;

void cs_open_plan_free(CsOpenPlan *plan);
int  cs_open_plan_add_clip(CsOpenPlan *plan, CsCore *core, const Clip *clip);
int  cs_open_plan_run(CsOpenPlan *plan, CsCore *core,
                      char *status_out, size_t status_sz);

#endif
