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
 * clipstar-gtk-window.c
 *
 * Main AdwApplicationWindow with virtualized GtkListView, fuzzy search bar,
 * async image thumbnails, keyboard-first navigation/selection, live sync,
 * and full TUI feature parity.
 */

#include "clipstar-gtk-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* =========================================================================
 * Formatting & badge helpers
 * ========================================================================= */

void cs_gtk_format_timestamp(int64_t ts, char *buf, size_t sz) {
    if (!buf || sz == 0) return;
    time_t t = (time_t)ts;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, sz, "%Y-%m-%d %H:%M", &tm);
}

int cs_gtk_format_expiry(int64_t expires_at, char *buf, size_t sz) {
    if (!buf || sz == 0 || expires_at <= 0) return 0;
    int64_t remaining = expires_at - (int64_t)time(NULL);
    if (remaining <= 0) {
        snprintf(buf, sz, "Expired — removing...");
    } else {
        int64_t days    = remaining / 86400;
        int64_t hours   = (remaining % 86400) / 3600;
        int64_t minutes = (remaining % 3600) / 60;
        int64_t seconds = remaining % 60;
        if (days > 0)
            snprintf(buf, sz, "Expires in %" PRId64 "d %02" PRId64 "h %02" PRId64 "m", days, hours, minutes);
        else if (hours > 0)
            snprintf(buf, sz, "Expires in %" PRId64 "h %02" PRId64 "m", hours, minutes);
        else if (minutes > 0)
            snprintf(buf, sz, "Expires in %" PRId64 "m %02" PRId64 "s", minutes, seconds);
        else
            snprintf(buf, sz, "Expires in %" PRId64 "s", seconds);
    }
    return 1;
}

const char *cs_gtk_badge_css_class(int type, gboolean all_missing) {
    if (all_missing) return "cs-badge-missing";
    switch (type) {
        case CS_TYPE_TEXT:   return "cs-badge-text";
        case CS_TYPE_IMAGE:  return "cs-badge-image";
        case CS_TYPE_FILE:   return "cs-badge-file";
        case CS_TYPE_FOLDER: return "cs-badge-folder";
        case CS_TYPE_URL:    return "cs-badge-url";
        case CS_TYPE_MULTI:  return "cs-badge-multi";
        default:             return "cs-badge-text";
    }
}

static const char *badge_label_for_clip(CsCore *core, const Clip *c, gboolean *out_missing) {
    if (out_missing) *out_missing = FALSE;
    if (!c) return "???";
    if (c->type == CS_TYPE_MULTI) {
        if (!cs_clip_is_multi_url(c) && cs_ops_clip_all_paths_missing(core, c)) {
            if (out_missing) *out_missing = TRUE;
            return "MISSING";
        }
        return "MULTI";
    }
    if ((c->type == CS_TYPE_FILE || c->type == CS_TYPE_FOLDER) &&
        cs_ops_clip_has_missing_path(core, c)) {
        if (out_missing) *out_missing = TRUE;
        return "MISSING";
    }
    switch (c->type) {
        case CS_TYPE_TEXT:   return "TEXT";
        case CS_TYPE_IMAGE:  return "IMAGE";
        case CS_TYPE_FILE:   return "FILE";
        case CS_TYPE_FOLDER: return "FOLDER";
        case CS_TYPE_URL:    return "URL";
        case CS_TYPE_MULTI:  return "MULTI";
        default:             return "???";
    }
}

/* =========================================================================
 * Toast & selection helpers
 * ========================================================================= */

void cs_gtk_show_toast(CsGtkApp *ctx, const char *msg) {
    if (!ctx || !ctx->toast_overlay || !msg || !msg[0]) return;
    char *safe = g_utf8_validate(msg, -1, NULL) ? NULL : g_utf8_make_valid(msg, -1);
    AdwToast *toast = adw_toast_new(safe ? safe : msg);
    g_free(safe);
    adw_toast_set_timeout(toast, 3);
    adw_toast_overlay_add_toast(ctx->toast_overlay, toast);
}

static const char *current_search_query(CsGtkApp *ctx) {
    if (!ctx || !ctx->search_active || !ctx->search_entry) return "";
    const char *q = gtk_editable_get_text(GTK_EDITABLE(ctx->search_entry));
    return q ? q : "";
}

static gboolean search_results_ready(CsGtkApp *ctx) {
    if (!ctx->search_active) return TRUE;
    const char *q = current_search_query(ctx);
    return q[0] != '\0';
}

static guint selected_count(CsGtkApp *ctx) {
    if (!ctx || !ctx->selection) return 0;
    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(ctx->selection));
    guint n = (guint)gtk_bitset_get_size(bs);
    gtk_bitset_unref(bs);
    return n;
}

static int collect_selected_or_focused_clips(CsGtkApp *ctx, Clip **out_clips) {
    *out_clips = NULL;
    if (!ctx || ctx->core.view_count <= 0) return 0;

    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(ctx->selection));
    guint n = (guint)gtk_bitset_get_size(bs);

    if (n == 0) {
        gtk_bitset_unref(bs);
        if ((int)ctx->focus_pos >= ctx->core.view_count) return 0;
        Clip *arr = g_new(Clip, 1);
        arr[0] = ctx->core.view[ctx->focus_pos];
        *out_clips = arr;
        return 1;
    }

    Clip *arr = g_new(Clip, n);
    int out_n = 0;
    for (guint i = 0; i < n; i++) {
        guint pos = gtk_bitset_get_nth(bs, i);
        if ((int)pos < ctx->core.view_count)
            arr[out_n++] = ctx->core.view[pos];
    }
    gtk_bitset_unref(bs);

    if (out_n == 0) {
        g_free(arr);
        return 0;
    }
    *out_clips = arr;
    return out_n;
}

static void select_single_pos(CsGtkApp *ctx, guint pos, gboolean scroll) {
    if (!ctx || ctx->core.view_count <= 0) return;
    if ((int)pos >= ctx->core.view_count) pos = (guint)(ctx->core.view_count - 1);

    gboolean already_unique =
        (selected_count(ctx) == 1 &&
         gtk_selection_model_is_selected(GTK_SELECTION_MODEL(ctx->selection), pos));
    gboolean pos_changed = (ctx->focus_pos != pos);

    ctx->focus_pos        = pos;
    ctx->sel_anchor       = (int)pos;
    ctx->sel_range_active = FALSE;

    if (!already_unique) {
        gtk_selection_model_select_item(GTK_SELECTION_MODEL(ctx->selection), pos, TRUE);
    }
    if (scroll && (pos_changed || !already_unique)) {
        gtk_list_view_scroll_to(ctx->list_view, pos, GTK_LIST_SCROLL_NONE, NULL);
    }
}

static void extend_selection_to(CsGtkApp *ctx, guint target) {
    if (!ctx || ctx->core.view_count <= 0) return;
    if ((int)target >= ctx->core.view_count) target = (guint)(ctx->core.view_count - 1);

    if (!ctx->sel_range_active) {
        ctx->sel_anchor = (int)ctx->focus_pos;
        ctx->sel_range_active = TRUE;
    }

    guint lo = (guint)ctx->sel_anchor < target ? (guint)ctx->sel_anchor : target;
    guint hi = (guint)ctx->sel_anchor < target ? target : (guint)ctx->sel_anchor;

    ctx->focus_pos = target;
    gtk_selection_model_select_range(GTK_SELECTION_MODEL(ctx->selection),
                                     lo, hi - lo + 1, TRUE);
    gtk_list_view_scroll_to(ctx->list_view, target, GTK_LIST_SCROLL_NONE, NULL);
}

/* =========================================================================
 * Header & footer updates
 * ========================================================================= */

static void update_header_subtitle(CsGtkApp *ctx) {
    if (!ctx || !ctx->window_title) return;
    char buf[96];
    if (ctx->search_active || current_search_query(ctx)[0] != '\0') {
        snprintf(buf, sizeof(buf), "%d/%d items",
                 ctx->core.view_count, ctx->core.total_clips);
    } else {
        snprintf(buf, sizeof(buf), "%d items", ctx->core.total_clips);
    }
    adw_window_title_set_subtitle(ctx->window_title, buf);
}

static int clip_index_by_id_local(const CsCore *core, int64_t id) {
    if (!core || id < 0) return -1;
    for (int i = 0; i < core->view_count; i++) {
        if (core->view[i].id == id) return i;
    }
    return -1;
}

static void resolve_pin_icons(CsGtkApp *ctx) {
    ctx->icon_pin   = "view-pin-symbolic";
    ctx->icon_unpin = "starred-symbolic";

    GdkDisplay *display = gdk_display_get_default();
    if (!display) return;
    GtkIconTheme *theme = gtk_icon_theme_get_for_display(display);
    if (!theme) return;

    if (gtk_icon_theme_has_icon(theme, "xapp-pin-symbolic") &&
        gtk_icon_theme_has_icon(theme, "xapp-unpin-symbolic")) {
        ctx->icon_pin   = "xapp-pin-symbolic";
        ctx->icon_unpin = "xapp-unpin-symbolic";
    } else if (gtk_icon_theme_has_icon(theme, "xsi-pin-symbolic") &&
               gtk_icon_theme_has_icon(theme, "xsi-unpin-symbolic")) {
        ctx->icon_pin   = "xsi-pin-symbolic";
        ctx->icon_unpin = "xsi-unpin-symbolic";
    }
}

static void update_pin_button(CsGtkApp *ctx, int cur_idx) {
    if (!ctx || !ctx->btn_pin) return;

    gboolean has_item = (cur_idx >= 0 && cur_idx < ctx->core.view_count);
    gboolean pinned   = has_item && (ctx->core.view[cur_idx].starred != 0);

    gtk_widget_set_sensitive(GTK_WIDGET(ctx->btn_pin), has_item);

    if (pinned != ctx->btn_pin_is_pinned) {
        ctx->btn_pin_is_pinned = pinned;
        gtk_button_set_icon_name(ctx->btn_pin,
                                 pinned ? ctx->icon_unpin : ctx->icon_pin);
        gtk_widget_set_tooltip_text(GTK_WIDGET(ctx->btn_pin),
                                    pinned ? "Unpin item (Ctrl-O)"
                                           : "Pin item (Ctrl-O)");
        if (pinned)
            gtk_widget_add_css_class(GTK_WIDGET(ctx->btn_pin), "cs-btn-unpin");
        else
            gtk_widget_remove_css_class(GTK_WIDGET(ctx->btn_pin), "cs-btn-unpin");
    }
}

static void update_footer_bar(CsGtkApp *ctx) {
    if (!ctx || !ctx->footer_detail || !ctx->footer_right) return;

    int64_t now_ms = cs_monotonic_ms();
    int cur_idx = (ctx->core.view_count > 0 &&
                   (int)ctx->focus_pos < ctx->core.view_count &&
                   search_results_ready(ctx))
        ? (int)ctx->focus_pos : -1;
    update_pin_button(ctx, cur_idx);
    int64_t cur_id = cur_idx >= 0 ? ctx->core.view[cur_idx].id : -1;

    /* Debounced left detail metadata */
    if (ctx->detail_displayed_id < 0 ||
        clip_index_by_id_local(&ctx->core, ctx->detail_displayed_id) < 0) {
        ctx->detail_pending_id   = cur_id;
        ctx->detail_displayed_id = cur_id;
        ctx->detail_changed_ms   = now_ms;
    } else if (ctx->detail_pending_id != cur_id) {
        ctx->detail_pending_id = cur_id;
        ctx->detail_changed_ms = now_ms;
    } else if (ctx->detail_displayed_id != ctx->detail_pending_id &&
               now_ms - ctx->detail_changed_ms >= CS_GTK_DETAIL_MS) {
        ctx->detail_displayed_id = ctx->detail_pending_id;
    }

    int det_idx = clip_index_by_id_local(&ctx->core, ctx->detail_displayed_id);
    if (det_idx >= 0) {
        const Clip *c = &ctx->core.view[det_idx];
        gboolean miss = FALSE;
        const char *lbl = badge_label_for_clip(&ctx->core, c, &miss);
        char det[256];
        snprintf(det, sizeof(det), "ID:%" PRId64 "  |  %s  |  %s",
                 c->id, lbl,
                 (c->mime_type && c->mime_type[0]) ? c->mime_type : "—");
        cs_gtk_set_label_utf8(ctx->footer_detail, det);
    } else {
        gtk_label_set_text(ctx->footer_detail, "No items");
    }

    /* Right-side indicator: selection count > expiry countdown > position */
    gtk_widget_remove_css_class(GTK_WIDGET(ctx->footer_right), "cs-footer-sel");
    gtk_widget_remove_css_class(GTK_WIDGET(ctx->footer_right), "cs-footer-expiry");

    guint sel_n = selected_count(ctx);
    if (ctx->expiry_focused_id != cur_id) {
        ctx->expiry_focused_id = cur_id;
        ctx->expiry_stable_ms  = now_ms;
    }
    gboolean expiry_ready = (cur_idx >= 0 &&
                             now_ms - ctx->expiry_stable_ms >= CS_GTK_DETAIL_MS);

    char right_buf[96] = {0};
    if (sel_n > 1) {
        snprintf(right_buf, sizeof(right_buf), "[%u items selected]", sel_n);
        gtk_widget_add_css_class(GTK_WIDGET(ctx->footer_right), "cs-footer-sel");
    } else if (expiry_ready &&
               ctx->core.view[cur_idx].generated &&
               ctx->core.view[cur_idx].expires_at > 0) {
        cs_gtk_format_expiry(ctx->core.view[cur_idx].expires_at,
                             right_buf, sizeof(right_buf));
        gtk_widget_add_css_class(GTK_WIDGET(ctx->footer_right), "cs-footer-expiry");
    } else if (ctx->core.view_count > 0 && cur_idx >= 0) {
        snprintf(right_buf, sizeof(right_buf), "%d / %d",
                 cur_idx + 1, ctx->core.view_count);
    }

    gtk_label_set_text(ctx->footer_right, right_buf);
}

/* =========================================================================
 * Sync & view refresh
 * ========================================================================= */

void cs_gtk_focus_clip_id(CsGtkApp *ctx, int64_t id) {
    if (!ctx || id < 0) return;
    int idx = clip_index_by_id_local(&ctx->core, id);
    if (idx >= 0) {
        select_single_pos(ctx, (guint)idx, TRUE);
        update_footer_bar(ctx);
    }
}

void cs_gtk_sync_view(CsGtkApp *ctx, gboolean force_db_reload, gboolean reset_focus) {
    if (!ctx) return;

    int64_t focused_id = -1;
    if (!reset_focus && ctx->core.view_count > 0 &&
        (int)ctx->focus_pos < ctx->core.view_count) {
        focused_id = ctx->core.view[ctx->focus_pos].id;
    }

    guint old_n = ctx->last_view_count;
    int changed = 0;
    const char *query = current_search_query(ctx);

    if (!cs_core_sync(&ctx->core, query, force_db_reload ? 1 : 0, &changed))
        return;

    if (!changed && !reset_focus && !ctx->first_present) {
        update_footer_bar(ctx);
        return;
    }

    ctx->last_view_count = ctx->core.view_count > 0 ? (guint)ctx->core.view_count : 0;
    cs_clip_list_model_notify_rebuilt(ctx->model, old_n);
    update_header_subtitle(ctx);

    if (ctx->core.view_count <= 0) {
        ctx->focus_pos = 0;
        gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(ctx->selection));
        update_footer_bar(ctx);
        return;
    }

    if (ctx->first_present) {
        ctx->first_present = FALSE;
        int target = 0;
        int cur_idx = clip_index_by_id_local(&ctx->core, ctx->core.active_clip_id);
        if (cur_idx >= 0 && ctx->core.view[cur_idx].starred) {
            target = cur_idx;
        } else {
            int first_unpinned = 0;
            while (first_unpinned < ctx->core.view_count &&
                   ctx->core.view[first_unpinned].starred) {
                first_unpinned++;
            }
            if (first_unpinned < ctx->core.view_count)
                target = first_unpinned;
        }
        select_single_pos(ctx, (guint)target, TRUE);
    } else if (reset_focus) {
        select_single_pos(ctx, 0, TRUE);
    } else {
        int new_idx = clip_index_by_id_local(&ctx->core, focused_id);
        if (new_idx >= 0) {
            select_single_pos(ctx, (guint)new_idx, FALSE);
        } else {
            guint clamped = ctx->focus_pos;
            if ((int)clamped >= ctx->core.view_count)
                clamped = (guint)(ctx->core.view_count - 1);
            select_single_pos(ctx, clamped, FALSE);
        }
    }

    update_footer_bar(ctx);
}

/* =========================================================================
 * Row factory (virtualized GtkListView items)
 * ========================================================================= */

typedef struct {
    CsGtkApp      *ctx;
    GtkWidget     *box;
    GtkLabel      *dot_label;
    GtkLabel      *num_label;
    GtkLabel      *badge_label;
    GtkLabel      *time_label;
    GtkLabel      *preview_label;
    GtkPicture    *thumb_picture;
    GCancellable  *thumb_cancel;
    CsClipRowItem *bound_item;
    gulong         changed_handler_id;
    int64_t        bound_clip_id;
    int64_t        bound_timestamp;
    int            bound_clip_type;
    gboolean       bound_had_thumb_req;
    char           badge_class[32];
} CsMainRowWidgets;

static void row_widgets_free(gpointer data) {
    CsMainRowWidgets *rw = data;
    if (!rw) return;
    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
        rw->bound_item = NULL;
    }
    if (rw->thumb_cancel) {
        g_cancellable_cancel(rw->thumb_cancel);
        g_object_unref(rw->thumb_cancel);
    }
    g_free(rw);
}

static void on_row_thumb_loaded(int64_t clip_id, int64_t timestamp,
                                GdkTexture *texture, gpointer userdata) {
    CsMainRowWidgets *rw = userdata;
    if (!rw || rw->bound_clip_id != clip_id || rw->bound_timestamp != timestamp)
        return;
    if (texture) {
        gtk_picture_set_paintable(rw->thumb_picture, GDK_PAINTABLE(texture));
        gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), TRUE);
    } else {
        gtk_picture_set_paintable(rw->thumb_picture, NULL);
        gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
    }
}

static void row_widgets_refresh(CsGtkApp *ctx, CsMainRowWidgets *rw,
                                CsClipRowItem *row_item) {
    const Clip *c = cs_clip_row_item_get_clip(row_item);
    if (!ctx || !rw || !c) return;

    int64_t  prev_clip_id   = rw->bound_clip_id;
    int64_t  prev_timestamp = rw->bound_timestamp;
    int      prev_clip_type = rw->bound_clip_type;
    gboolean prev_had_thumb = rw->bound_had_thumb_req;

    rw->bound_clip_id   = c->id;
    rw->bound_timestamp = c->timestamp;
    rw->bound_clip_type = c->type;

    /* Active indicator */
    if (c->id == ctx->core.active_clip_id) {
        gtk_label_set_text(rw->dot_label, "◉");
        gtk_widget_add_css_class(GTK_WIDGET(rw->dot_label), "cs-dot-active");
    } else {
        gtk_label_set_text(rw->dot_label, " ");
        gtk_widget_remove_css_class(GTK_WIDGET(rw->dot_label), "cs-dot-active");
    }

    /* Pin / index */
    if (c->starred) {
        gtk_label_set_text(rw->num_label, "▶");
        gtk_widget_add_css_class(GTK_WIDGET(rw->num_label), "cs-pin-mark");
    } else {
        int pos = (int)cs_clip_row_item_get_position(row_item);
        int pinned = cs_clip_row_item_get_pinned_count(row_item);
        char nbuf[16];
        snprintf(nbuf, sizeof(nbuf), "%d", (pos - pinned) + 1);
        gtk_label_set_text(rw->num_label, nbuf);
        gtk_widget_remove_css_class(GTK_WIDGET(rw->num_label), "cs-pin-mark");
    }

    /* Badge */
    gboolean is_missing = FALSE;
    const char *label = badge_label_for_clip(&ctx->core, c, &is_missing);
    const char *cls   = cs_gtk_badge_css_class(c->type, is_missing);
    if (strcmp(rw->badge_class, cls) != 0) {
        if (rw->badge_class[0])
            gtk_widget_remove_css_class(GTK_WIDGET(rw->badge_label), rw->badge_class);
        gtk_widget_add_css_class(GTK_WIDGET(rw->badge_label), cls);
        snprintf(rw->badge_class, sizeof(rw->badge_class), "%s", cls);
    }
    gtk_label_set_text(rw->badge_label, label);

    /* Timestamp */
    char ts_buf[32];
    cs_gtk_format_timestamp(c->timestamp, ts_buf, sizeof(ts_buf));
    gtk_label_set_text(rw->time_label, ts_buf);

    /* Preview text + Pango match highlight */
    const char *query = current_search_query(ctx);
    if (c->type == CS_TYPE_IMAGE) {
        char img_label[512];
        snprintf(img_label, sizeof(img_label), "%s  [%s]",
                 (c->preview && c->preview[0]) ? c->preview : "Copied image",
                 (c->mime_type && c->mime_type[0]) ? c->mime_type : "binary");
        cs_gtk_set_label_utf8_highlighted(
            rw->preview_label, img_label,
            (query[0] && c->match_count > 0) ? c->match_pos : NULL,
            (query[0] && c->match_count > 0) ? c->match_len : NULL,
            (query[0] && c->match_count > 0) ? c->match_count : 0);
    } else {
        const char *prev = c->preview ? c->preview : "";
        cs_gtk_set_label_utf8_highlighted(
            rw->preview_label, prev,
            (query[0] && c->match_count > 0) ? c->match_pos : NULL,
            (query[0] && c->match_count > 0) ? c->match_len : NULL,
            (query[0] && c->match_count > 0) ? c->match_count : 0);
    }

    /* Async thumbnail for IMAGE blobs, FILE items, and file-list MULTI items */
    gboolean wants_thumb =
        (c->type == CS_TYPE_IMAGE) ||
        (c->type == CS_TYPE_FILE && !is_missing) ||
        (c->type == CS_TYPE_MULTI && !cs_clip_is_multi_url(c) && !is_missing);

    rw->bound_had_thumb_req = wants_thumb;

    if (wants_thumb) {
        gboolean same_thumb = (prev_had_thumb &&
                               prev_clip_id == c->id &&
                               prev_timestamp == c->timestamp &&
                               prev_clip_type == c->type);
        if (!same_thumb) {
            if (rw->thumb_cancel) {
                g_cancellable_cancel(rw->thumb_cancel);
                g_clear_object(&rw->thumb_cancel);
            }
            GdkTexture *cached = NULL;
            if (cs_thumb_cache_lookup_clip(ctx->thumb_cache, c->id, c->type,
                                           c->timestamp, &cached)) {
                if (cached) {
                    gtk_picture_set_paintable(rw->thumb_picture, GDK_PAINTABLE(cached));
                    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), TRUE);
                } else {
                    gtk_picture_set_paintable(rw->thumb_picture, NULL);
                    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
                }
            } else {
                gtk_picture_set_paintable(rw->thumb_picture, NULL);
                gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
                rw->thumb_cancel = g_cancellable_new();
                cs_thumb_cache_load_clip_async(ctx->thumb_cache, c->id, c->type,
                                               c->timestamp, rw->thumb_cancel,
                                               on_row_thumb_loaded, rw);
            }
        }
    } else {
        if (rw->thumb_cancel) {
            g_cancellable_cancel(rw->thumb_cancel);
            g_clear_object(&rw->thumb_cancel);
        }
        if (gtk_widget_get_visible(GTK_WIDGET(rw->thumb_picture))) {
            gtk_picture_set_paintable(rw->thumb_picture, NULL);
            gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
        }
    }
}

static void on_row_item_changed(CsClipRowItem *item, gpointer userdata) {
    CsMainRowWidgets *rw = userdata;
    if (!rw || !rw->ctx || rw->bound_item != item) return;
    row_widgets_refresh(rw->ctx, rw, item);
}

static void on_row_setup(GtkSignalListItemFactory *factory,
                         GtkListItem *list_item,
                         gpointer userdata) {
    (void)factory;

    CsMainRowWidgets *rw = g_new0(CsMainRowWidgets, 1);
    rw->ctx             = userdata;
    rw->bound_clip_id   = -1;
    rw->bound_timestamp = -1;

    rw->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(rw->box, "cs-row");

    rw->dot_label = GTK_LABEL(gtk_label_new(" "));
    gtk_widget_add_css_class(GTK_WIDGET(rw->dot_label), "cs-dot");
    gtk_label_set_width_chars(rw->dot_label, 1);

    rw->num_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->num_label), "cs-num");
    gtk_label_set_width_chars(rw->num_label, 4);
    gtk_label_set_xalign(rw->num_label, 1.0f);

    rw->badge_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->badge_label), "cs-badge");
    gtk_label_set_width_chars(rw->badge_label, 7);
    gtk_label_set_xalign(rw->badge_label, 0.5f);

    rw->time_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->time_label), "cs-time");
    gtk_label_set_width_chars(rw->time_label, 16);
    gtk_label_set_xalign(rw->time_label, 0.0f);

    rw->preview_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->preview_label), "cs-preview");
    gtk_widget_set_hexpand(GTK_WIDGET(rw->preview_label), TRUE);
    gtk_label_set_xalign(rw->preview_label, 0.0f);
    gtk_label_set_single_line_mode(rw->preview_label, TRUE);
    gtk_label_set_ellipsize(rw->preview_label, PANGO_ELLIPSIZE_END);

    rw->thumb_picture = GTK_PICTURE(gtk_picture_new());
    gtk_widget_add_css_class(GTK_WIDGET(rw->thumb_picture), "cs-thumb");
    gtk_widget_set_size_request(GTK_WIDGET(rw->thumb_picture),
                                CS_GTK_THUMB_W, CS_GTK_THUMB_H);
    gtk_picture_set_content_fit(rw->thumb_picture, GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(rw->thumb_picture, TRUE);
    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);

    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->dot_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->num_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->badge_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->time_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->preview_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->thumb_picture));

    g_object_set_data_full(G_OBJECT(rw->box), "cs-row-widgets", rw, row_widgets_free);
    gtk_list_item_set_child(list_item, rw->box);
}

static void on_row_bind(GtkSignalListItemFactory *factory,
                        GtkListItem *list_item,
                        gpointer userdata) {
    (void)factory;
    CsGtkApp *ctx = userdata;
    GtkWidget *box = gtk_list_item_get_child(list_item);
    CsMainRowWidgets *rw = g_object_get_data(G_OBJECT(box), "cs-row-widgets");
    CsClipRowItem *row_item = CS_CLIP_ROW_ITEM(gtk_list_item_get_item(list_item));
    if (!rw || !row_item) return;

    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
    }
    rw->bound_item = row_item;
    rw->changed_handler_id = g_signal_connect(row_item, "changed",
                                              G_CALLBACK(on_row_item_changed), rw);
    row_widgets_refresh(ctx, rw, row_item);
}

static void on_row_unbind(GtkSignalListItemFactory *factory,
                          GtkListItem *list_item,
                          gpointer userdata) {
    (void)factory;
    (void)userdata;
    GtkWidget *box = gtk_list_item_get_child(list_item);
    CsMainRowWidgets *rw = g_object_get_data(G_OBJECT(box), "cs-row-widgets");
    if (!rw) return;
    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
    }
    rw->bound_item          = NULL;
    rw->bound_clip_id       = -1;
    rw->bound_timestamp     = -1;
    rw->bound_clip_type     = -1;
    rw->bound_had_thumb_req = FALSE;
    if (rw->thumb_cancel) {
        g_cancellable_cancel(rw->thumb_cancel);
        g_clear_object(&rw->thumb_cancel);
    }
    gtk_picture_set_paintable(rw->thumb_picture, NULL);
    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
}

/* =========================================================================
 * Actions (Copy, Open, Pin, Delete, Delete All, Share, QR)
 * ========================================================================= */

static void enter_search_mode(CsGtkApp *ctx) {
    if (!ctx->search_active) {
        ctx->search_restore_valid = TRUE;
        ctx->search_restore_pos   = ctx->focus_pos;
        ctx->search_restore_id    = (ctx->core.view_count > 0 &&
                                     (int)ctx->focus_pos < ctx->core.view_count)
            ? ctx->core.view[ctx->focus_pos].id : -1;
    }
    ctx->search_active = TRUE;
    gtk_search_bar_set_search_mode(ctx->search_bar, TRUE);
    gtk_widget_grab_focus(GTK_WIDGET(ctx->search_entry));
    gtk_editable_set_position(GTK_EDITABLE(ctx->search_entry), -1);
    update_header_subtitle(ctx);
    update_footer_bar(ctx);
}

static void exit_search_mode(CsGtkApp *ctx, gboolean restore_pos) {
    ctx->search_active = FALSE;
    gtk_editable_set_text(GTK_EDITABLE(ctx->search_entry), "");
    gtk_search_bar_set_search_mode(ctx->search_bar, FALSE);

    cs_gtk_sync_view(ctx, FALSE, FALSE);

    if (restore_pos && ctx->search_restore_valid && ctx->core.view_count > 0) {
        int idx = clip_index_by_id_local(&ctx->core, ctx->search_restore_id);
        if (idx >= 0) {
            select_single_pos(ctx, (guint)idx, TRUE);
        } else {
            guint pos = ctx->search_restore_pos;
            if ((int)pos >= ctx->core.view_count)
                pos = (guint)(ctx->core.view_count - 1);
            select_single_pos(ctx, pos, TRUE);
        }
    }
    ctx->search_restore_valid = FALSE;
    ctx->search_restore_id    = -1;
    gtk_widget_grab_focus(GTK_WIDGET(ctx->list_view));
    update_header_subtitle(ctx);
    update_footer_bar(ctx);
}

static void do_copy_action(CsGtkApp *ctx) {
    if (!search_results_ready(ctx)) return;
    Clip *batch = NULL;
    int count = collect_selected_or_focused_clips(ctx, &batch);
    if (count <= 0) return;

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    int ok = cs_ops_copy_clips(&ctx->core, batch, count, status, sizeof(status));
    g_free(batch);

    if (ok) {
        cs_gtk_window_dismiss(ctx);
    } else {
        if (status[0]) cs_gtk_show_toast(ctx, status);
        else           cs_gtk_show_toast(ctx, "Could not copy item to clipboard.");
        if (ctx->core.view_count > 0)
            select_single_pos(ctx, ctx->focus_pos, FALSE);
    }
}

static void do_open_action(CsGtkApp *ctx) {
    if (!search_results_ready(ctx)) return;
    Clip *batch = NULL;
    int count = collect_selected_or_focused_clips(ctx, &batch);
    if (count <= 0) return;

    if (count == 1) {
        Clip c = batch[0];
        g_free(batch);

        if (c.type == CS_TYPE_TEXT) {
            cs_gtk_show_text_editor_dialog(ctx, c.id);
            return;
        }
        if (cs_clip_is_multi_url(&c)) {
            char *txt = cs_core_get_text_alloc(&ctx->core, c.id);
            int nurls = 0;
            char **urls = cs_ops_url_list_from_text_alloc(txt, &nurls);
            free(txt);
            if (!urls || nurls <= 0) {
                cs_ops_free_string_list(urls, nurls);
                cs_gtk_show_toast(ctx, "Cannot read multiple URL clipboard.");
                return;
            }
            cs_gtk_show_multi_dialog(ctx, c.id, urls, nurls, 1);
            return;
        }
        if (c.type == CS_TYPE_FILE || c.type == CS_TYPE_FOLDER || c.type == CS_TYPE_MULTI) {
            char *txt = cs_core_get_text_alloc(&ctx->core, c.id);
            int pcount = cs_ops_count_file_paths_in_payload(txt);
            if (pcount > 1) {
                int npaths = 0;
                char **paths = cs_ops_file_paths_from_payload_alloc(txt, &npaths);
                free(txt);
                if (!paths || npaths <= 1) {
                    cs_ops_free_string_list(paths, npaths);
                    cs_gtk_show_toast(ctx, "Cannot read multiple file clipboard.");
                    return;
                }
                cs_gtk_show_multi_dialog(ctx, c.id, paths, npaths, 0);
                return;
            }
            free(txt);
        }

        CsOpenPlan plan = {0};
        if (cs_open_plan_add_clip(&plan, &ctx->core, &c) <= 0) {
            cs_open_plan_free(&plan);
            cs_gtk_show_toast(ctx, "Cannot open item: target is missing or unavailable.");
            return;
        }
        char status[CS_SHARE_MESSAGE_LEN] = {0};
        cs_open_plan_run(&plan, &ctx->core, status, sizeof(status));
        cs_open_plan_free(&plan);
        if (status[0]) cs_gtk_show_toast(ctx, status);
        return;
    }

    for (int i = 0; i < count; i++) {
        if (batch[i].type == CS_TYPE_TEXT) {
            g_free(batch);
            cs_gtk_show_toast(ctx, "TEXT items can only be edited one at a time.");
            return;
        }
    }

    CsOpenPlan plan = {0};
    int ok = 1;
    for (int i = 0; i < count; i++) {
        if (cs_open_plan_add_clip(&plan, &ctx->core, &batch[i]) <= 0) {
            ok = 0;
            break;
        }
    }
    g_free(batch);

    if (!ok) {
        cs_open_plan_free(&plan);
        cs_gtk_show_toast(ctx, "Could not prepare all selected items for opening.");
        return;
    }

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    int opened_all = cs_open_plan_run(&plan, &ctx->core, status, sizeof(status));
    cs_open_plan_free(&plan);
    if (status[0]) cs_gtk_show_toast(ctx, status);
    if (opened_all && ctx->core.view_count > 0)
        select_single_pos(ctx, ctx->focus_pos, FALSE);
}

static void do_toggle_pin_action(CsGtkApp *ctx) {
    if (!search_results_ready(ctx)) return;
    if (ctx->core.view_count <= 0 || (int)ctx->focus_pos >= ctx->core.view_count) return;

    int64_t cid = ctx->core.view[ctx->focus_pos].id;
    int rc = cs_core_toggle_pin(&ctx->core, cid, 5, NULL);
    if (rc == 0) {
        cs_gtk_show_toast(ctx, "Cannot pin more than 5 items.");
        return;
    }
    if (rc < 0) return;

    cs_gtk_sync_view(ctx, FALSE, FALSE);
    cs_gtk_focus_clip_id(ctx, cid);
}

typedef struct {
    CsGtkApp *ctx;
    int64_t  *ids;
    int       count;
    gboolean  delete_all;
} CsDeleteReq;

static void delete_req_free(CsDeleteReq *r) {
    if (!r) return;
    g_free(r->ids);
    g_free(r);
}

static void on_delete_confirm_response(GObject *source, GAsyncResult *res, gpointer userdata) {
    CsDeleteReq *req = userdata;
    CsGtkApp *ctx = req->ctx;
    const char *choice = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), res);
    ctx->modal_open = FALSE;

    if (g_strcmp0(choice, "delete") == 0) {
        int64_t active_before = cs_db_get_active_clip_id(ctx->core.db);
        if (req->delete_all) {
            int normal_count = 0;
            for (int i = 0; i < ctx->core.view_count; i++)
                if (!ctx->core.view[i].starred) normal_count++;
            cs_core_delete_all_unpinned(&ctx->core);
            int64_t restored = cs_core_sync_clipboard_if_active_was_deleted(&ctx->core, active_before);
            cs_gtk_sync_view(ctx, FALSE, TRUE);
            if (restored >= 0) cs_gtk_focus_clip_id(ctx, restored);
            char msg[64];
            snprintf(msg, sizeof(msg), "Deleted %d normal items.", normal_count);
            cs_gtk_show_toast(ctx, msg);
        } else {
            for (int i = 0; i < req->count; i++)
                cs_core_delete_clip(&ctx->core, req->ids[i]);
            int64_t restored = cs_core_sync_clipboard_if_active_was_deleted(&ctx->core, active_before);
            if (restored >= 0 && ctx->search_active)
                exit_search_mode(ctx, FALSE);
            else
                cs_gtk_sync_view(ctx, FALSE, FALSE);
            if (restored >= 0) cs_gtk_focus_clip_id(ctx, restored);
            if (req->count > 1) {
                char msg[64];
                snprintf(msg, sizeof(msg), "Deleted %d items.", req->count);
                cs_gtk_show_toast(ctx, msg);
            } else {
                cs_gtk_show_toast(ctx, "Deleted item.");
            }
        }
    }

    delete_req_free(req);
    gtk_widget_grab_focus(ctx->search_active
                          ? GTK_WIDGET(ctx->search_entry)
                          : GTK_WIDGET(ctx->list_view));
}

static void do_delete_action(CsGtkApp *ctx) {
    if (!search_results_ready(ctx)) return;
    Clip *batch = NULL;
    int count = collect_selected_or_focused_clips(ctx, &batch);
    if (count <= 0) return;

    for (int i = 0; i < count; i++) {
        if (batch[i].starred) {
            g_free(batch);
            cs_gtk_show_toast(ctx, count > 1
                              ? "Selection contains pinned items. Unpin them first."
                              : "Pinned items cannot be deleted. Unpin first.");
            return;
        }
    }

    CsDeleteReq *req = g_new0(CsDeleteReq, 1);
    req->ctx   = ctx;
    req->count = count;
    req->ids   = g_new(int64_t, count);
    for (int i = 0; i < count; i++) req->ids[i] = batch[i].id;

    char heading[64];
    char *body = NULL;
    if (count > 1) {
        snprintf(heading, sizeof(heading), "Delete %d selected items?", count);
        body = g_strdup("This action cannot be undone.");
    } else {
        snprintf(heading, sizeof(heading), "Delete this item?");
        const char *prev = (batch[0].type == CS_TYPE_IMAGE)
            ? "[image]"
            : ((batch[0].preview && batch[0].preview[0]) ? batch[0].preview : "[empty]");
        body = cs_gtk_utf8_trunc_dup(prev, 180);
    }
    g_free(batch);

    AdwAlertDialog *dlg = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, body));
    g_free(body);
    adw_alert_dialog_add_responses(dlg, "cancel", "Cancel", "delete", "Delete", NULL);
    adw_alert_dialog_set_response_appearance(dlg, "delete", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(dlg, "delete");
    adw_alert_dialog_set_close_response(dlg, "cancel");

    ctx->modal_open = TRUE;
    adw_alert_dialog_choose(dlg, GTK_WIDGET(ctx->window), NULL,
                            on_delete_confirm_response, req);
}

static void do_delete_all_action(CsGtkApp *ctx) {
    if (ctx->core.total_clips <= 0) return;
    int pinned = cs_core_count_pinned_clips(&ctx->core);
    int normal = ctx->core.total_clips - pinned;
    if (normal <= 0) {
        cs_gtk_show_toast(ctx, "No normal items to delete. Unpin items first.");
        return;
    }

    CsDeleteReq *req = g_new0(CsDeleteReq, 1);
    req->ctx        = ctx;
    req->delete_all = TRUE;

    char heading[96];
    snprintf(heading, sizeof(heading), "Delete all %d normal items?", normal);
    AdwAlertDialog *dlg = ADW_ALERT_DIALOG(
        adw_alert_dialog_new(heading, "Pinned items will be kept."));
    adw_alert_dialog_add_responses(dlg, "cancel", "Cancel", "delete", "Delete All", NULL);
    adw_alert_dialog_set_response_appearance(dlg, "delete", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(dlg, "cancel");
    adw_alert_dialog_set_close_response(dlg, "cancel");

    ctx->modal_open = TRUE;
    adw_alert_dialog_choose(dlg, GTK_WIDGET(ctx->window), NULL,
                            on_delete_confirm_response, req);
}

static void do_ipc_action(CsGtkApp *ctx, CsShareOperation op) {
    if (!search_results_ready(ctx)) return;
    Clip *batch = NULL;
    int count = collect_selected_or_focused_clips(ctx, &batch);
    if (count <= 0) return;

    char status[CS_SHARE_MESSAGE_LEN] = {0};
    cs_ipc_request_clips(batch, count, op, status, sizeof(status));
    g_free(batch);
    if (status[0]) cs_gtk_show_toast(ctx, status);
}

/* =========================================================================
 * Polling timer (live DB updates & Share/QR completion)
 * ========================================================================= */

static gboolean on_poll_tick(gpointer userdata) {
    CsGtkApp *ctx = userdata;
    if (!ctx || !ctx->window || !gtk_widget_get_visible(GTK_WIDGET(ctx->window))) {
        ctx->poll_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    /* Poll daemon share/QR completion */
    char msg[CS_SHARE_MESSAGE_LEN] = {0};
    int success = 0;
    int64_t clip_id = -1;
    if (cs_ipc_tracker_poll(&ctx->share_tracker, &ctx->core,
                            msg, sizeof(msg), &success, &clip_id)) {
        if (msg[0]) cs_gtk_show_toast(ctx, msg);
        if (success && clip_id > 0) {
            ctx->share_pending = TRUE;
            ctx->share_pending_clip_id = clip_id;
            ctx->share_pending_deadline_ms = cs_monotonic_ms() + 4000;
        }
    }

    if (ctx->share_pending) {
        if (ctx->search_active) exit_search_mode(ctx, FALSE);
        cs_gtk_sync_view(ctx, FALSE, FALSE);
        int idx = clip_index_by_id_local(&ctx->core, ctx->share_pending_clip_id);
        if (idx >= 0) {
            select_single_pos(ctx, (guint)idx, TRUE);
            ctx->share_pending = FALSE;
        } else if (cs_monotonic_ms() >= ctx->share_pending_deadline_ms) {
            ctx->share_pending = FALSE;
        }
    } else {
        cs_gtk_sync_view(ctx, FALSE, FALSE);
    }

    return G_SOURCE_CONTINUE;
}

void cs_gtk_start_polling(CsGtkApp *ctx) {
    if (!ctx || ctx->poll_timer_id != 0) return;
    ctx->poll_timer_id = g_timeout_add(CS_GTK_REFRESH_MS, on_poll_tick, ctx);
}

void cs_gtk_stop_polling(CsGtkApp *ctx) {
    if (!ctx || ctx->poll_timer_id == 0) return;
    g_source_remove(ctx->poll_timer_id);
    ctx->poll_timer_id = 0;
}

/* =========================================================================
 * Keyboard & widget signal handlers
 * ========================================================================= */

static void on_search_changed(GtkSearchEntry *entry, gpointer userdata) {
    (void)entry;
    CsGtkApp *ctx = userdata;
    cs_gtk_sync_view(ctx, FALSE, TRUE);
}

static void on_search_bar_mode_notify(GObject *obj, GParamSpec *pspec, gpointer userdata) {
    (void)pspec;
    CsGtkApp *ctx = userdata;
    gboolean enabled = gtk_search_bar_get_search_mode(GTK_SEARCH_BAR(obj));
    if (!enabled && ctx->search_active)
        exit_search_mode(ctx, TRUE);
}

static void on_list_activate(GtkListView *list_view, guint position, gpointer userdata) {
    (void)list_view;
    CsGtkApp *ctx = userdata;
    select_single_pos(ctx, position, FALSE);
    do_copy_action(ctx);
}

static void on_selection_changed(GtkSelectionModel *model, guint position,
                                 guint n_items, gpointer userdata) {
    (void)model;
    (void)position;
    (void)n_items;
    CsGtkApp *ctx = userdata;
    GtkBitset *bs = gtk_selection_model_get_selection(model);
    guint n = (guint)gtk_bitset_get_size(bs);
    if (n == 1) {
        ctx->focus_pos = gtk_bitset_get_nth(bs, 0);
        ctx->sel_anchor = (int)ctx->focus_pos;
        ctx->sel_range_active = FALSE;
    }
    gtk_bitset_unref(bs);
    update_footer_bar(ctx);
}

static guint list_page_step(CsGtkApp *ctx) {
    int h = gtk_widget_get_height(GTK_WIDGET(ctx->list_view));
    int rows = h / 40;
    return rows > 1 ? (guint)rows : 10;
}

static gboolean on_window_key_pressed(GtkEventControllerKey *ctrl,
                                      guint keyval,
                                      guint keycode,
                                      GdkModifierType state,
                                      gpointer userdata) {
    (void)ctrl;
    (void)keycode;
    CsGtkApp *ctx = userdata;
    if (ctx->modal_open) return FALSE;

    gboolean mod_ctrl  = (state & GDK_CONTROL_MASK) != 0;
    gboolean mod_shift = (state & GDK_SHIFT_MASK) != 0;
    gboolean mod_alt   = (state & GDK_ALT_MASK) != 0;

    /* Ctrl-? / Ctrl-_ -> contextual Help */
    if (mod_ctrl && (keyval == GDK_KEY_question || keyval == GDK_KEY_slash ||
                     keyval == GDK_KEY_underscore)) {
        cs_gtk_show_help_dialog(ctx, GTK_WIDGET(ctx->window),
                                ctx->search_active ? CS_GTK_HELP_SEARCH
                                                   : CS_GTK_HELP_MAIN);
        return TRUE;
    }

    if (ctx->search_active) {
        if (keyval == GDK_KEY_Escape) {
            if (selected_count(ctx) > 1) {
                select_single_pos(ctx, ctx->focus_pos, FALSE);
            } else {
                exit_search_mode(ctx, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
            do_copy_action(ctx);
            return TRUE;
        }
        if (keyval == GDK_KEY_Up || (mod_ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_P))) {
            if (!search_results_ready(ctx)) return TRUE;
            if (ctx->focus_pos > 0) {
                if (mod_shift && keyval == GDK_KEY_Up)
                    extend_selection_to(ctx, ctx->focus_pos - 1);
                else
                    select_single_pos(ctx, ctx->focus_pos - 1, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Down || (mod_ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_N))) {
            if (!search_results_ready(ctx)) return TRUE;
            if ((int)(ctx->focus_pos + 1) < ctx->core.view_count) {
                if (mod_shift && keyval == GDK_KEY_Down)
                    extend_selection_to(ctx, ctx->focus_pos + 1);
                else
                    select_single_pos(ctx, ctx->focus_pos + 1, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Page_Up) {
            if (!search_results_ready(ctx)) return TRUE;
            guint step = list_page_step(ctx);
            guint t = ctx->focus_pos > step ? ctx->focus_pos - step : 0;
            if (mod_shift) extend_selection_to(ctx, t);
            else           select_single_pos(ctx, t, TRUE);
            return TRUE;
        }
        if (keyval == GDK_KEY_Page_Down) {
            if (!search_results_ready(ctx) || ctx->core.view_count <= 0) return TRUE;
            guint step = list_page_step(ctx);
            guint maxp = (guint)(ctx->core.view_count - 1);
            guint t = ctx->focus_pos + step <= maxp ? ctx->focus_pos + step : maxp;
            if (mod_shift) extend_selection_to(ctx, t);
            else           select_single_pos(ctx, t, TRUE);
            return TRUE;
        }
        if (mod_shift && keyval == GDK_KEY_Home) {
            if (search_results_ready(ctx)) extend_selection_to(ctx, 0);
            return TRUE;
        }
        if (mod_shift && keyval == GDK_KEY_End) {
            if (search_results_ready(ctx) && ctx->core.view_count > 0)
                extend_selection_to(ctx, (guint)(ctx->core.view_count - 1));
            return TRUE;
        }
        if (keyval == GDK_KEY_Delete && !mod_ctrl && !mod_shift) {
            do_delete_action(ctx);
            return TRUE;
        }
        if (mod_ctrl && (keyval == GDK_KEY_o || keyval == GDK_KEY_O)) {
            do_toggle_pin_action(ctx);
            return TRUE;
        }
        if (mod_ctrl && (keyval == GDK_KEY_g || keyval == GDK_KEY_G)) {
            do_ipc_action(ctx, CS_SHARE_OP_GENERATE);
            return TRUE;
        }
        if (mod_ctrl && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
            do_ipc_action(ctx, CS_SHARE_OP_QR_CODE);
            return TRUE;
        }
        /* Let GtkSearchEntry handle all typing & readline-style edits */
        return FALSE;
    }

    /* Normal mode shortcuts */
    if (!mod_ctrl && !mod_alt && keyval == GDK_KEY_slash) {
        enter_search_mode(ctx);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_f || keyval == GDK_KEY_F)) {
        enter_search_mode(ctx);
        return TRUE;
    }
    if (!mod_ctrl && !mod_alt && (keyval == GDK_KEY_a || keyval == GDK_KEY_A)) {
        cs_gtk_show_about_dialog(ctx);
        return TRUE;
    }
    if (keyval == GDK_KEY_Up ||
        (!mod_ctrl && !mod_alt && keyval == GDK_KEY_p) ||
        (mod_ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_P))) {
        if (ctx->focus_pos > 0) {
            if (mod_shift && keyval == GDK_KEY_Up)
                extend_selection_to(ctx, ctx->focus_pos - 1);
            else
                select_single_pos(ctx, ctx->focus_pos - 1, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Down ||
        (!mod_ctrl && !mod_alt && keyval == GDK_KEY_n) ||
        (mod_ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_N))) {
        if ((int)(ctx->focus_pos + 1) < ctx->core.view_count) {
            if (mod_shift && keyval == GDK_KEY_Down)
                extend_selection_to(ctx, ctx->focus_pos + 1);
            else
                select_single_pos(ctx, ctx->focus_pos + 1, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Page_Up || (mod_ctrl && keyval == GDK_KEY_b)) {
        guint step = list_page_step(ctx);
        guint t = ctx->focus_pos > step ? ctx->focus_pos - step : 0;
        if (mod_shift) extend_selection_to(ctx, t);
        else           select_single_pos(ctx, t, TRUE);
        return TRUE;
    }
    if (keyval == GDK_KEY_Page_Down || (mod_ctrl && keyval == GDK_KEY_v)) {
        if (ctx->core.view_count > 0) {
            guint step = list_page_step(ctx);
            guint maxp = (guint)(ctx->core.view_count - 1);
            guint t = ctx->focus_pos + step <= maxp ? ctx->focus_pos + step : maxp;
            if (mod_shift) extend_selection_to(ctx, t);
            else           select_single_pos(ctx, t, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Home) {
        if (mod_shift) extend_selection_to(ctx, 0);
        else           select_single_pos(ctx, 0, TRUE);
        return TRUE;
    }
    if (keyval == GDK_KEY_End) {
        if (ctx->core.view_count > 0) {
            guint maxp = (guint)(ctx->core.view_count - 1);
            if (mod_shift) extend_selection_to(ctx, maxp);
            else           select_single_pos(ctx, maxp, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        do_copy_action(ctx);
        return TRUE;
    }
    if (!mod_ctrl && !mod_alt && keyval == GDK_KEY_space) {
        do_open_action(ctx);
        return TRUE;
    }
    if (keyval == GDK_KEY_Delete) {
        if (mod_shift) do_delete_all_action(ctx);
        else           do_delete_action(ctx);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_o || keyval == GDK_KEY_O)) {
        do_toggle_pin_action(ctx);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_g || keyval == GDK_KEY_G)) {
        do_ipc_action(ctx, CS_SHARE_OP_GENERATE);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
        do_ipc_action(ctx, CS_SHARE_OP_QR_CODE);
        return TRUE;
    }
    if (keyval == GDK_KEY_F5 || (!mod_ctrl && !mod_alt && keyval == GDK_KEY_r)) {
        cs_gtk_sync_view(ctx, TRUE, FALSE);
        cs_gtk_show_toast(ctx, "History reloaded.");
        return TRUE;
    }
    if (keyval == GDK_KEY_Escape) {
        if (selected_count(ctx) > 1) {
            select_single_pos(ctx, ctx->focus_pos, FALSE);
        } else {
            cs_gtk_window_dismiss(ctx);
        }
        return TRUE;
    }
    if (!mod_ctrl && !mod_alt && (keyval == GDK_KEY_q || keyval == GDK_KEY_Q)) {
        cs_gtk_window_dismiss(ctx);
        return TRUE;
    }

    return FALSE;
}

static void on_btn_search(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsGtkApp *ctx = userdata;
    if (ctx->search_active) exit_search_mode(ctx, TRUE);
    else                    enter_search_mode(ctx);
}

static void on_btn_reload(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsGtkApp *ctx = userdata;
    cs_gtk_sync_view(ctx, TRUE, FALSE);
    cs_gtk_show_toast(ctx, "History reloaded.");
}

static void on_btn_pin(GtkButton *btn, gpointer userdata) {
    (void)btn;
    do_toggle_pin_action(userdata);
}

static void on_btn_help(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsGtkApp *ctx = userdata;
    cs_gtk_show_help_dialog(ctx, GTK_WIDGET(ctx->window),
                            ctx->search_active ? CS_GTK_HELP_SEARCH
                                               : CS_GTK_HELP_MAIN);
}

static void on_btn_about(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsGtkApp *ctx = userdata;
    if (!ctx->search_active)
        cs_gtk_show_about_dialog(ctx);
}

static gboolean on_close_request(GtkWindow *win, gpointer userdata) {
    (void)win;
    CsGtkApp *ctx = userdata;
    if (ctx->resident_mode) {
        cs_gtk_window_dismiss(ctx);
        return TRUE; /* keep pre-warmed hidden window alive */
    }
    cs_gtk_stop_polling(ctx);
    return FALSE;
}

/* =========================================================================
 * Public window lifecycle
 * ========================================================================= */

void cs_gtk_window_dismiss(CsGtkApp *ctx) {
    if (!ctx || !ctx->window) return;
    if (ctx->resident_mode) {
        cs_gtk_stop_polling(ctx);
        if (ctx->search_active)
            exit_search_mode(ctx, FALSE);
        gtk_widget_set_visible(GTK_WIDGET(ctx->window), FALSE);
    } else {
        cs_gtk_stop_polling(ctx);
        gtk_window_close(GTK_WINDOW(ctx->window));
    }
}

void cs_gtk_window_present_and_sync(CsGtkApp *ctx) {
    if (!ctx || !ctx->window) return;
    ctx->first_present = TRUE;
    cs_gtk_sync_view(ctx, FALSE, FALSE);
    gtk_window_present(GTK_WINDOW(ctx->window));
    gtk_widget_grab_focus(GTK_WIDGET(ctx->list_view));
    cs_gtk_start_polling(ctx);
}

void cs_gtk_window_build(CsGtkApp *ctx) {
    ctx->window = ADW_APPLICATION_WINDOW(
        adw_application_window_new(GTK_APPLICATION(ctx->app)));
    gtk_window_set_default_size(GTK_WINDOW(ctx->window), 1040, 660);
    gtk_window_set_title(GTK_WINDOW(ctx->window), "clipstar");
    gtk_window_set_icon_name(GTK_WINDOW(ctx->window), "clipstar");

    g_signal_connect(ctx->window, "close-request",
                     G_CALLBACK(on_close_request), ctx);

    /* Top HeaderBar */
    AdwHeaderBar *header = ADW_HEADER_BAR(adw_header_bar_new());
    ctx->window_title = ADW_WINDOW_TITLE(adw_window_title_new("clipstar", "0 items"));
    adw_header_bar_set_title_widget(header, GTK_WIDGET(ctx->window_title));

    GtkWidget *btn_search = gtk_button_new_from_icon_name("system-search-symbolic");
    gtk_widget_set_tooltip_text(btn_search, "Search (/)");
    g_signal_connect(btn_search, "clicked", G_CALLBACK(on_btn_search), ctx);
    adw_header_bar_pack_start(header, btn_search);

    GtkWidget *btn_reload = gtk_button_new_from_icon_name("view-refresh-symbolic");
    gtk_widget_set_tooltip_text(btn_reload, "Reload (r / F5)");
    g_signal_connect(btn_reload, "clicked", G_CALLBACK(on_btn_reload), ctx);
    adw_header_bar_pack_start(header, btn_reload);

    GtkWidget *btn_about = gtk_button_new_from_icon_name("help-about-symbolic");
    gtk_widget_set_tooltip_text(btn_about, "About clipstar (a)");
    g_signal_connect(btn_about, "clicked", G_CALLBACK(on_btn_about), ctx);
    adw_header_bar_pack_end(header, btn_about);

    GtkWidget *btn_help = gtk_button_new_from_icon_name("preferences-desktop-keyboard-shortcuts-symbolic");
    gtk_widget_set_tooltip_text(btn_help, "Shortcuts (Ctrl-?)");
    g_signal_connect(btn_help, "clicked", G_CALLBACK(on_btn_help), ctx);
    adw_header_bar_pack_end(header, btn_help);

    resolve_pin_icons(ctx);
    ctx->btn_pin_is_pinned = FALSE;
    GtkWidget *btn_pin = gtk_button_new_from_icon_name(ctx->icon_pin);
    ctx->btn_pin = GTK_BUTTON(btn_pin);
    gtk_widget_set_tooltip_text(btn_pin, "Pin item (Ctrl-O)");
    g_signal_connect(btn_pin, "clicked", G_CALLBACK(on_btn_pin), ctx);
    adw_header_bar_pack_end(header, btn_pin);

    /* Search bar */
    ctx->search_entry = GTK_SEARCH_ENTRY(gtk_search_entry_new());
    gtk_search_entry_set_search_delay(ctx->search_entry, 0);
    gtk_widget_set_hexpand(GTK_WIDGET(ctx->search_entry), TRUE);
    gtk_search_entry_set_placeholder_text(
        ctx->search_entry, "Search history… (use url: to search URLs)");
    g_signal_connect(ctx->search_entry, "search-changed",
                     G_CALLBACK(on_search_changed), ctx);

    ctx->search_bar = GTK_SEARCH_BAR(gtk_search_bar_new());
    gtk_search_bar_set_child(ctx->search_bar, GTK_WIDGET(ctx->search_entry));
    gtk_search_bar_connect_entry(ctx->search_bar, GTK_EDITABLE(ctx->search_entry));
    gtk_search_bar_set_show_close_button(ctx->search_bar, TRUE);
    g_signal_connect(ctx->search_bar, "notify::search-mode-enabled",
                     G_CALLBACK(on_search_bar_mode_notify), ctx);

    /* Virtualized ListView */
    ctx->model     = cs_clip_list_model_new(&ctx->core);
    ctx->selection = gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(ctx->model)));
    g_signal_connect(ctx->selection, "selection-changed",
                     G_CALLBACK(on_selection_changed), ctx);

    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup",  G_CALLBACK(on_row_setup),  ctx);
    g_signal_connect(factory, "bind",   G_CALLBACK(on_row_bind),   ctx);
    g_signal_connect(factory, "unbind", G_CALLBACK(on_row_unbind), ctx);

    ctx->list_view = GTK_LIST_VIEW(
        gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(ctx->selection)), factory));
    gtk_widget_add_css_class(GTK_WIDGET(ctx->list_view), "cs-listview");
    gtk_list_view_set_single_click_activate(ctx->list_view, FALSE);
    g_signal_connect(ctx->list_view, "activate",
                     G_CALLBACK(on_list_activate), ctx);

    GtkWidget *scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled),
                                  GTK_WIDGET(ctx->list_view));

    /* Footer bar */
    GtkWidget *footer_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(footer_box, "cs-footer");

    ctx->footer_detail = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(ctx->footer_detail), "cs-footer-detail");
    gtk_widget_set_hexpand(GTK_WIDGET(ctx->footer_detail), TRUE);
    gtk_label_set_xalign(ctx->footer_detail, 0.0f);
    gtk_label_set_ellipsize(ctx->footer_detail, PANGO_ELLIPSIZE_END);

    ctx->footer_right = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(ctx->footer_right), "cs-footer-right");
    gtk_label_set_xalign(ctx->footer_right, 1.0f);

    gtk_box_append(GTK_BOX(footer_box), GTK_WIDGET(ctx->footer_detail));
    gtk_box_append(GTK_BOX(footer_box), GTK_WIDGET(ctx->footer_right));

    /* Assemble ToolbarView + ToastOverlay */
    AdwToolbarView *toolbar_view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(toolbar_view, GTK_WIDGET(header));
    adw_toolbar_view_add_top_bar(toolbar_view, GTK_WIDGET(ctx->search_bar));
    adw_toolbar_view_set_content(toolbar_view, scrolled);
    adw_toolbar_view_add_bottom_bar(toolbar_view, footer_box);

    ctx->toast_overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(ctx->toast_overlay, GTK_WIDGET(toolbar_view));
    adw_application_window_set_content(ctx->window, GTK_WIDGET(ctx->toast_overlay));

    /* Capture-phase keyboard controller for full TUI keybindings */
    GtkEventController *key_ctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(key_ctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(key_ctrl, "key-pressed",
                     G_CALLBACK(on_window_key_pressed), ctx);
    gtk_widget_add_controller(GTK_WIDGET(ctx->window), key_ctrl);
}
