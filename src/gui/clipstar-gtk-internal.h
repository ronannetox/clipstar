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
 * clipstar-gtk-internal.h
 *
 * Private declarations shared across the GTK4 / libadwaita frontend modules.
 */

#ifndef CLIPSTAR_GTK_INTERNAL_H
#define CLIPSTAR_GTK_INTERNAL_H

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "../common.h"
#include "../clipstar-core.h"
#include "../clipstar-ops.h"
#include "../clipstar-ipc.h"

#include <adwaita.h>
#include <gtk/gtk.h>

#include <inttypes.h>
#include <stdint.h>

#define CS_GTK_APP_ID      "io.github.ronannetox.clipstar"
#define CS_GTK_REFRESH_MS  100
#define CS_GTK_DETAIL_MS   250
#define CS_GTK_THUMB_W     56
#define CS_GTK_THUMB_H     36
#define CS_GTK_THUMB_CAP   256

typedef enum {
    CS_GTK_HELP_MAIN = 0,
    CS_GTK_HELP_SEARCH,
    CS_GTK_HELP_MULTI_URL,
    CS_GTK_HELP_MULTI_FILES,
    CS_GTK_HELP_MULTI_URL_SEARCH,
    CS_GTK_HELP_MULTI_FILES_SEARCH
} CsGtkHelpContext;

/* --- Virtualized Main List Model --- */
#define CS_TYPE_CLIP_ROW_ITEM (cs_clip_row_item_get_type())
G_DECLARE_FINAL_TYPE(CsClipRowItem, cs_clip_row_item, CS, CLIP_ROW_ITEM, GObject)

#define CS_TYPE_CLIP_LIST_MODEL (cs_clip_list_model_get_type())
G_DECLARE_FINAL_TYPE(CsClipListModel, cs_clip_list_model, CS, CLIP_LIST_MODEL, GObject)

CsClipListModel *cs_clip_list_model_new(CsCore *core);
void             cs_clip_list_model_notify_rebuilt(CsClipListModel *model, guint old_count);
const Clip      *cs_clip_row_item_get_clip(CsClipRowItem *item);
guint            cs_clip_row_item_get_position(CsClipRowItem *item);
int              cs_clip_row_item_get_pinned_count(CsClipRowItem *item);

/* --- Virtualized MULTI List Model --- */
#define CS_TYPE_MULTI_ROW_ITEM (cs_multi_row_item_get_type())
G_DECLARE_FINAL_TYPE(CsMultiRowItem, cs_multi_row_item, CS, MULTI_ROW_ITEM, GObject)

#define CS_TYPE_MULTI_LIST_MODEL (cs_multi_list_model_get_type())
G_DECLARE_FINAL_TYPE(CsMultiListModel, cs_multi_list_model, CS, MULTI_LIST_MODEL, GObject)

CsMultiListModel  *cs_multi_list_model_new(char **items, int total_count,
                                           const CsListMatch *matches, int view_count,
                                           int is_url_list);
void               cs_multi_list_model_update(CsMultiListModel *model,
                                              char **items, int total_count,
                                              const CsListMatch *matches, int view_count);
const char        *cs_multi_row_item_get_text(CsMultiRowItem *item);
const CsListMatch *cs_multi_row_item_get_match(CsMultiRowItem *item);
guint              cs_multi_row_item_get_position(CsMultiRowItem *item);
int                cs_multi_row_item_is_url(CsMultiRowItem *item);

/* --- Pango highlight & UTF-8 safety helpers --- */
PangoAttrList *cs_gtk_build_match_attrs(const char *utf8,
                                        const int *match_pos,
                                        const int *match_len,
                                        int match_count);
void           cs_gtk_set_label_utf8(GtkLabel *label, const char *str);
void           cs_gtk_set_label_utf8_highlighted(GtkLabel *label,
                                                 const char *str,
                                                 const int *match_pos,
                                                 const int *match_len,
                                                 int match_count);
char          *cs_gtk_utf8_trunc_dup(const char *str, int max_chars);

/* --- Async LRU Thumbnail Cache (IMAGE blobs + FILE/MULTI local files) --- */
typedef struct CsThumbCache CsThumbCache;
typedef void (*CsThumbCallback)(int64_t clip_id, int64_t timestamp,
                                GdkTexture *texture, gpointer userdata);
typedef void (*CsFileThumbCallback)(const char *path,
                                    GdkTexture *texture, gpointer userdata);

CsThumbCache *cs_thumb_cache_new(const char *db_path);
void          cs_thumb_cache_free(CsThumbCache *cache);
gboolean      cs_thumb_cache_lookup_clip(CsThumbCache *cache,
                                         int64_t clip_id,
                                         int clip_type,
                                         int64_t timestamp,
                                         GdkTexture **out_texture);
void          cs_thumb_cache_load_clip_async(CsThumbCache *cache,
                                             int64_t clip_id,
                                             int clip_type,
                                             int64_t timestamp,
                                             GCancellable *cancellable,
                                             CsThumbCallback callback,
                                             gpointer userdata);
gboolean      cs_thumb_cache_lookup_file(CsThumbCache *cache,
                                         const char *path,
                                         GdkTexture **out_texture);
void          cs_thumb_cache_load_file_async(CsThumbCache *cache,
                                             const char *path,
                                             GCancellable *cancellable,
                                             CsFileThumbCallback callback,
                                             gpointer userdata);

/* --- Application Context --- */
typedef struct {
    AdwApplication       *app;
    AdwApplicationWindow *window;
    AdwToastOverlay      *toast_overlay;
    AdwWindowTitle       *window_title;
    GtkSearchBar         *search_bar;
    GtkSearchEntry       *search_entry;
    GtkListView          *list_view;
    GtkMultiSelection    *selection;
    CsClipListModel      *model;

    GtkLabel             *footer_detail;
    GtkLabel             *footer_right;
    GtkWidget            *footer_right_box;
    GtkButton            *btn_pin;
    const char           *icon_pin;
    const char           *icon_unpin;
    gboolean              btn_pin_is_pinned;

    CsCore                core;
    CsShareTracker        share_tracker;
    CsThumbCache         *thumb_cache;

    gboolean              resident_mode;
    gboolean              background_start;
    gboolean              search_active;
    gboolean              first_present;
    gboolean              modal_open;

    guint                 focus_pos;
    int                   sel_anchor;
    gboolean              sel_range_active;
    int64_t               search_restore_id;
    guint                 search_restore_pos;
    gboolean              search_restore_valid;

    int64_t               share_pending_clip_id;
    int64_t               share_pending_deadline_ms;
    gboolean              share_pending;

    int64_t               detail_pending_id;
    int64_t               detail_displayed_id;
    int64_t               detail_changed_ms;
    int64_t               expiry_focused_id;
    int64_t               expiry_stable_ms;

    guint                 poll_timer_id;
    guint                 last_view_count;
} CsGtkApp;

/* --- Window & UI functions --- */
void cs_gtk_window_build(CsGtkApp *ctx);
void cs_gtk_window_present_and_sync(CsGtkApp *ctx);
void cs_gtk_window_dismiss(CsGtkApp *ctx);
void cs_gtk_show_toast(CsGtkApp *ctx, const char *msg);
void cs_gtk_sync_view(CsGtkApp *ctx, gboolean force_db_reload, gboolean reset_focus);
void cs_gtk_focus_clip_id(CsGtkApp *ctx, int64_t id);
void cs_gtk_start_polling(CsGtkApp *ctx);
void cs_gtk_stop_polling(CsGtkApp *ctx);
void cs_gtk_format_timestamp(int64_t ts, char *buf, size_t sz);
int  cs_gtk_format_expiry(int64_t expires_at, char *buf, size_t sz);
const char *cs_gtk_badge_css_class(int type, gboolean all_missing);

/* --- Dialogs --- */
void cs_gtk_show_about_dialog(CsGtkApp *ctx);
void cs_gtk_show_help_dialog(CsGtkApp *ctx, GtkWidget *parent, CsGtkHelpContext context);
void cs_gtk_show_text_editor_dialog(CsGtkApp *ctx, int64_t clip_id);
void cs_gtk_show_multi_dialog(CsGtkApp *ctx, int64_t clip_id,
                              char **items, int count, int is_url_list);

#endif
