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
 * clipstar-core.h
 *
 * UI-agnostic clipboard store, incremental SQLite cache (PRAGMA data_version),
 * fast UTF-8 fuzzy search engine, and clipboard/DB operations shared by the
 * ncurses TUI and any future graphical frontend.
 */

#ifndef CLIPSTAR_CORE_H
#define CLIPSTAR_CORE_H

#include "common.h"

#include <sqlite3.h>
#include <stddef.h>
#include <stdint.h>

#define CS_SEARCH_MAX   256
#define CS_FUZZY_MAX_CP 2048

typedef struct {
    int64_t  id;
    int      type;
    char    *preview;
    char    *mime_type;
    int64_t  timestamp;
    int      starred;
    int64_t  pinned_at;
    int      generated;
    int64_t  expires_at;
    int      selected;
    int      fuzzy_score;
    int      match_pos[64];
    int      match_len[64];
    int      match_count;
} Clip;

typedef struct {
    Clip     clip;
    uint32_t preview_cp_off;
    int      preview_cp_len;
    uint32_t mime_cp_off;
    int      mime_cp_len;
    char     id_str[24];
    int      id_str_len;
} CsCachedClip;

typedef struct {
    sqlite3      *db;
    int           fts_ready;

    /* Master cache loaded from SQLite (reloaded only when DB changes) */
    CsCachedClip *all_clips;
    int           all_count;
    int           all_cap;

    /* Contiguous arenas for all_clips:
     * - cp_arena: accent-folded lowercase UTF-32 codepoints (fast matching)
     * - cp_lower_arena: lowercase UTF-32 codepoints WITH accents preserved
     * - cp_bonus_arena: precomputed per-position boundary bonuses (incl. CamelCase)
     */
    uint32_t     *cp_arena;
    uint32_t     *cp_lower_arena;
    uint8_t      *cp_bonus_arena;
    size_t        cp_arena_len;
    size_t        cp_arena_cap;

    /* Active filtered/sorted view exposed to frontends (borrows preview/mime
     * strings from all_clips; zero per-clip allocations during search) */
    Clip         *view;
    int           view_count;
    int           view_cap;

    int           total_clips;
    int64_t       active_clip_id;
    int64_t       min_expires_at;
    int64_t       next_expiry_cleanup_ms;

    /* Incremental DB change tracking */
    int           cache_valid;
    int           cache_dirty;
    int64_t       cached_data_version;
    int           cached_total_changes;

    /* Last query used to build view */
    int           view_valid;
    char          last_query[CS_SEARCH_MAX];
} CsCore;

int64_t cs_monotonic_ms(void);

/* Lifecycle */
void cs_core_init(CsCore *core);
int  cs_core_open(CsCore *core, const char *db_path);
void cs_core_close(CsCore *core);

/* FTS5 index management */
int  cs_core_fts_setup(CsCore *core);
int  cs_core_fts_sync(CsCore *core);

/* Incremental sync & in-memory search */
void cs_core_invalidate(CsCore *core);
int  cs_core_sync(CsCore *core, const char *search_query,
                  int force_db_reload, int *out_changed);

/* Fast O(L) UTF-8 codepoint conversion & fuzzy scoring */
typedef struct {
    int index;
    int fuzzy_score;
    int match_pos[64];
    int match_len[64];
    int match_count;
} CsListMatch;

int  cs_utf8_to_cps(const char *src, uint32_t *out, int cap);
int  cs_fuzzy_score_cps(const uint32_t *needle, int nlen,
                        const uint32_t *hay, int hlen,
                        const char *hay_utf8,
                        int *match_pos_out, int *match_len_out,
                        int *match_count_out);
int  cs_fuzzy_filter_strings(const char *const *items, int count,
                             const char *query, int is_url_list,
                             CsListMatch *out_matches, int out_cap);

/* Clip metadata helpers */
const char *cs_type_label(int type);
int  cs_clip_is_multi_url(const Clip *c);
int  cs_text_is_only_whitespace(const char *text);

/* Database operations */
int     cs_core_delete_clip(CsCore *core, int64_t id);
int     cs_core_delete_all_unpinned(CsCore *core);
int     cs_core_count_pinned_clips(CsCore *core);
int     cs_core_toggle_pin(CsCore *core, int64_t id, int max_pins, int *out_pinned);
void    cs_core_touch_clip(CsCore *core, int64_t id);
int     cs_core_clip_exists(CsCore *core, int64_t id);
int     cs_core_clip_is_pinned(CsCore *core, int64_t id);
int     cs_core_get_type(CsCore *core, int64_t id);
int64_t cs_core_get_latest_clip_id(CsCore *core);
char   *cs_core_get_text_alloc(CsCore *core, int64_t id);
unsigned char *cs_core_get_blob_alloc(CsCore *core, int64_t id, size_t *out_len);
char   *cs_core_get_mime_type_alloc(CsCore *core, int64_t id);
int64_t cs_core_get_generated_url_expires_at(CsCore *core, const char *url);
int     cs_core_update_text_clip(CsCore *core, int64_t id, const char *text);

/* Daemon guard helpers */
void cs_core_clear_edited_text_guard(CsCore *core);
int  cs_core_set_edited_text_guard(CsCore *core, int64_t id, const char *text);
void cs_core_set_opened_paths_guard(CsCore *core, const char *const *paths, int count);
void cs_core_set_opened_path_guard(CsCore *core, const char *path);
void cs_core_clear_multi_url_guard(CsCore *core);
void cs_core_set_multi_url_guard(CsCore *core, const char *text);

/* File payload & clipboard helpers */
int   cs_is_file_payload_header_line(const char *line);
char *cs_trim_file_line(char *line);
char *cs_file_line_to_path_alloc(const char *line);
char *cs_build_gnome_file_payload(const char *raw_text, size_t *out_len);
int   cs_clipboard_pipe(const void *buf, int nbytes,
                        const char *use_mime,
                        const char *wayland_display,
                        const char *x_display);
int     cs_core_clipboard_set(CsCore *core, int64_t id, int type, const char *mime_type);
int64_t cs_core_sync_clipboard_with_previous_active(CsCore *core);
int64_t cs_core_sync_clipboard_if_active_was_deleted(CsCore *core, int64_t active_before);

#endif
