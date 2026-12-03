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
 * clipstar-gtk-dialogs.c
 *
 * Native libadwaita dialogs:
 * - About dialog (main window normal mode only)
 * - Contextual keyboard shortcuts Help dialog
 * - Native TEXT viewer/editor dialog + async external VISUAL/EDITOR launch
 * - URL MULTI & FILE/FOLDER MULTI dialogs with live fuzzy search (url: default)
 */

#include "clipstar-gtk-internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wordexp.h>

/* =========================================================================
 * About Dialog (Main Window Normal Mode Only)
 * ========================================================================= */

static void on_simple_dialog_closed(AdwDialog *dlg, gpointer userdata) {
    (void)dlg;
    CsGtkApp *ctx = userdata;
    if (ctx) {
        ctx->modal_open = FALSE;
        gtk_widget_grab_focus(ctx->search_active
                              ? GTK_WIDGET(ctx->search_entry)
                              : GTK_WIDGET(ctx->list_view));
    }
}

void cs_gtk_show_about_dialog(CsGtkApp *ctx) {
    if (!ctx || !ctx->window || ctx->search_active || ctx->modal_open) return;

    AdwAboutDialog *about = ADW_ABOUT_DIALOG(adw_about_dialog_new());
    adw_about_dialog_set_application_name(about, "clipstar");
    adw_about_dialog_set_application_icon(about, "clipstar");
    adw_about_dialog_set_version(about, CLIPSTAR_VERSION);
    adw_about_dialog_set_developer_name(about, "Ronan Neto");

    const char *devs[] = { "Ronan Neto <ronannetox@gmail.com>", NULL };
    adw_about_dialog_set_developers(about, devs);
    adw_about_dialog_set_copyright(about, "© 2026 Ronan Neto");
    adw_about_dialog_set_license_type(about, GTK_LICENSE_GPL_3_0);
    adw_about_dialog_set_website(about, "https://github.com/ronannetox/clipstar");
    adw_about_dialog_set_comments(
        about,
        "Fast, keyboard-driven clipboard history manager for X11 and Wayland (via XWayland).");

    int pinned = cs_core_count_pinned_clips(&ctx->core);
    char debug_buf[1536];
    snprintf(debug_buf, sizeof(debug_buf),
             "Version: %s\n"
             "Frontend: GTK4 / libadwaita (%s mode)\n"
             "History: %d stored items (%d/5 pinned, max %d)\n"
             "Database: %s\n",
             CLIPSTAR_VERSION,
             ctx->resident_mode ? "resident" : "standalone",
             ctx->core.total_clips, pinned, CS_MAX_HISTORY,
             g_db_path[0] ? g_db_path : "(unknown)");
    adw_about_dialog_set_debug_info(about, debug_buf);

    ctx->modal_open = TRUE;
    g_signal_connect(about, "closed", G_CALLBACK(on_simple_dialog_closed), ctx);
    adw_dialog_present(ADW_DIALOG(about), GTK_WIDGET(ctx->window));
}

/* =========================================================================
 * Contextual Shortcuts Help Dialog
 * ========================================================================= */

typedef struct {
    const char *key;
    const char *desc;
} CsHelpItem;

typedef struct {
    const char       *section;
    const CsHelpItem *items;
    int               count;
} CsHelpGroup;

static void add_help_groups(AdwPreferencesPage *page,
                            const CsHelpGroup *groups, int group_count) {
    for (int g = 0; g < group_count; g++) {
        AdwPreferencesGroup *grp = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
        char *esc_sec = g_markup_escape_text(groups[g].section, -1);
        adw_preferences_group_set_title(grp, esc_sec);
        g_free(esc_sec);
        for (int i = 0; i < groups[g].count; i++) {
            AdwActionRow *row = ADW_ACTION_ROW(adw_action_row_new());
            adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), FALSE);
            adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row),
                                          groups[g].items[i].desc);
            GtkWidget *pill = gtk_label_new(groups[g].items[i].key);
            gtk_widget_add_css_class(pill, "cs-keycap");
            gtk_widget_set_valign(pill, GTK_ALIGN_CENTER);
            adw_action_row_add_suffix(row, pill);
            adw_preferences_group_add(grp, GTK_WIDGET(row));
        }
        adw_preferences_page_add(page, grp);
    }
}

typedef struct {
    CsGtkApp  *ctx;
    gboolean   owns_main_modal;
} CsHelpCloseData;

static void on_help_dialog_closed(AdwDialog *dlg, gpointer userdata) {
    (void)dlg;
    CsHelpCloseData *cd = userdata;
    if (cd->owns_main_modal && cd->ctx) {
        cd->ctx->modal_open = FALSE;
        gtk_widget_grab_focus(cd->ctx->search_active
                              ? GTK_WIDGET(cd->ctx->search_entry)
                              : GTK_WIDGET(cd->ctx->list_view));
    }
    g_free(cd);
}

void cs_gtk_show_help_dialog(CsGtkApp *ctx, GtkWidget *parent,
                             CsGtkHelpContext context) {
    if (!parent) return;

    static const CsHelpItem main_nav[] = {
        { "↑ / ↓, Ctrl+P / N", "Move the cursor" },
        { "PgUp / PgDn",       "Move one page" },
        { "Home / End",        "Jump to first or last item" },
        { "Shift + Arrows",    "Extend multi-selection" },
        { "Ctrl + Click",      "Toggle one item" },
    };
    static const CsHelpItem main_act[] = {
        { "Enter / Double-click", "Copy focused item or selection" },
        { "Space",                "Open item, edit TEXT, or open MULTI" },
        { "/",                    "Start fuzzy search" },
        { "Delete",               "Delete item or selection" },
        { "Shift+Delete",         "Delete all unpinned items" },
        { "Ctrl+O",               "Pin or unpin item (max 5)" },
        { "Ctrl+G",               "Create paste or shorten URLs" },
        { "Ctrl+R",               "Generate SVG QR code" },
        { "r / F5",               "Reload history from database" },
        { "a",                    "About clipstar (main window only)" },
        { "Ctrl+?",               "Open contextual shortcuts help" },
        { "Esc / q",              "Clear selection, or hide / quit" },
    };
    static const CsHelpItem search_filters[] = {
        { "url:<query>", "Search URLs only (URLs excluded by default)" },
        { "term1 term2", "Match all terms in any order" },
    };
    static const CsHelpItem search_act[] = {
        { "↑ / ↓, Ctrl+P / N", "Move through results" },
        { "Shift + Arrows",    "Extend result selection" },
        { "Enter",             "Copy result or selection" },
        { "Delete",            "Delete result or selection" },
        { "Ctrl+O",            "Pin or unpin result" },
        { "Ctrl+G / Ctrl+R",   "Share/shorten or generate QR" },
        { "Esc",               "Clear selection or exit search" },
    };
    static const CsHelpItem multi_url_act[] = {
        { "/",               "Start search (url: pre-filled)" },
        { "Enter",           "Copy URL or selection" },
        { "Space",           "Open URL or selection in browser" },
        { "Delete",          "Remove URL or selection" },
        { "Ctrl+G",          "Shorten URL under cursor" },
        { "Ctrl+R",          "Generate QR for URL under cursor" },
        { "Esc",             "Clear selection or close MULTI" },
    };
    static const CsHelpItem multi_file_act[] = {
        { "/",               "Start fuzzy search" },
        { "Enter",           "Copy path or selection" },
        { "Space",           "Open path or selection" },
        { "Delete",          "Remove path or selection" },
        { "Esc",             "Clear selection or close MULTI" },
    };
    static const CsHelpItem multi_search_act[] = {
        { "↑ / ↓, Ctrl+P / N", "Move through filtered results" },
        { "Shift + Arrows",    "Extend result selection" },
        { "Enter",             "Copy result or selection" },
        { "Delete",            "Remove result or selection" },
        { "Ctrl+G / Ctrl+R",   "Shorten or QR (URL MULTI only)" },
        { "Esc",               "Clear selection or exit search" },
    };

    const char *title = "Keyboard Shortcuts";
    AdwPreferencesPage *page = ADW_PREFERENCES_PAGE(adw_preferences_page_new());

    if (context == CS_GTK_HELP_MAIN) {
        title = "Normal Mode Shortcuts";
        const CsHelpGroup groups[] = {
            { "Navigation & Selection", main_nav, (int)G_N_ELEMENTS(main_nav) },
            { "Actions",                main_act, (int)G_N_ELEMENTS(main_act) },
        };
        add_help_groups(page, groups, (int)G_N_ELEMENTS(groups));
    } else if (context == CS_GTK_HELP_SEARCH) {
        title = "Search Mode Shortcuts";
        const CsHelpGroup groups[] = {
            { "Query Filters",  search_filters, (int)G_N_ELEMENTS(search_filters) },
            { "Result Actions", search_act,     (int)G_N_ELEMENTS(search_act) },
        };
        add_help_groups(page, groups, (int)G_N_ELEMENTS(groups));
    } else if (context == CS_GTK_HELP_MULTI_URL) {
        title = "URL MULTI Shortcuts";
        const CsHelpGroup groups[] = {
            { "Navigation & Selection", main_nav,      (int)G_N_ELEMENTS(main_nav) },
            { "URL MULTI Actions",      multi_url_act, (int)G_N_ELEMENTS(multi_url_act) },
        };
        add_help_groups(page, groups, (int)G_N_ELEMENTS(groups));
    } else if (context == CS_GTK_HELP_MULTI_FILES) {
        title = "FILE/FOLDER MULTI Shortcuts";
        const CsHelpGroup groups[] = {
            { "Navigation & Selection",   main_nav,       (int)G_N_ELEMENTS(main_nav) },
            { "FILE/FOLDER MULTI Actions", multi_file_act, (int)G_N_ELEMENTS(multi_file_act) },
        };
        add_help_groups(page, groups, (int)G_N_ELEMENTS(groups));
    } else {
        title = (context == CS_GTK_HELP_MULTI_URL_SEARCH)
            ? "URL MULTI Search Shortcuts"
            : "FILE/FOLDER MULTI Search Shortcuts";
        const CsHelpGroup groups[] = {
            { "Query Filters",  search_filters,   (int)G_N_ELEMENTS(search_filters) },
            { "Result Actions", multi_search_act, (int)G_N_ELEMENTS(multi_search_act) },
        };
        add_help_groups(page, groups, (int)G_N_ELEMENTS(groups));
    }

    AdwHeaderBar *hb = ADW_HEADER_BAR(adw_header_bar_new());
    adw_header_bar_set_title_widget(hb, GTK_WIDGET(adw_window_title_new(title, NULL)));

    AdwToolbarView *tv = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(tv, GTK_WIDGET(hb));
    adw_toolbar_view_set_content(tv, GTK_WIDGET(page));

    AdwDialog *dlg = adw_dialog_new();
    adw_dialog_set_title(dlg, title);
    adw_dialog_set_content_width(dlg, 560);
    adw_dialog_set_content_height(dlg, 520);
    adw_dialog_set_child(dlg, GTK_WIDGET(tv));

    CsHelpCloseData *cd = g_new0(CsHelpCloseData, 1);
    cd->ctx = ctx;
    cd->owns_main_modal = (ctx && parent == GTK_WIDGET(ctx->window) && !ctx->modal_open);
    if (cd->owns_main_modal) ctx->modal_open = TRUE;

    g_signal_connect(dlg, "closed", G_CALLBACK(on_help_dialog_closed), cd);
    adw_dialog_present(dlg, parent);
}

/* =========================================================================
 * Native TEXT Viewer / Editor Dialog + Async External Editor
 * ========================================================================= */

typedef struct {
    CsGtkApp    *ctx;
    AdwDialog   *dlg;
    GtkTextView *text_view;
    GtkWidget   *btn_save;
    GtkWidget   *btn_ext;
    AdwBanner   *banner;
    int64_t      clip_id;
    char        *original;
    char        *ext_temp_path;
    guint        ext_watch_id;
    gboolean     ext_running;
    gboolean     closed;
} CsTextEditorState;

static void text_editor_free(CsTextEditorState *st) {
    if (!st) return;
    if (st->ext_watch_id != 0) {
        g_source_remove(st->ext_watch_id);
        st->ext_watch_id = 0;
    }
    if (st->ext_temp_path) {
        unlink(st->ext_temp_path);
        free(st->ext_temp_path);
        st->ext_temp_path = NULL;
    }
    free(st->original);
    g_free(st);
}

static char *text_view_get_all_text(GtkTextView *tv) {
    GtkTextBuffer *buf = gtk_text_view_get_buffer(tv);
    GtkTextIter start, end;
    gtk_text_buffer_get_start_iter(buf, &start);
    gtk_text_buffer_get_end_iter(buf, &end);
    return gtk_text_buffer_get_text(buf, &start, &end, FALSE);
}

static void text_editor_commit(CsTextEditorState *st, const char *edited) {
    int new_type = CS_TYPE_TEXT;
    char status[CS_SHARE_MESSAGE_LEN] = {0};
    CsEditResult er = cs_ops_save_edited_text(&st->ctx->core, st->clip_id,
                                              st->original, edited,
                                              &new_type,
                                              status, sizeof(status));
    if (er == CS_EDIT_ERR_INVALID) {
        if (status[0]) cs_gtk_show_toast(st->ctx, status);
        return;
    }

    if (er == CS_EDIT_SAVED || er == CS_EDIT_SAVED_NO_CLIPBOARD) {
        cs_gtk_sync_view(st->ctx, FALSE, FALSE);
        cs_gtk_focus_clip_id(st->ctx, st->clip_id);
    }
    if (status[0]) cs_gtk_show_toast(st->ctx, status);
    adw_dialog_close(st->dlg);
}

static void on_text_save_clicked(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsTextEditorState *st = userdata;
    if (!st || st->ext_running) return;

    char *edited = text_view_get_all_text(st->text_view);
    text_editor_commit(st, edited ? edited : "");
    g_free(edited);
}

static void on_text_cancel_clicked(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsTextEditorState *st = userdata;
    if (st && st->dlg) adw_dialog_close(st->dlg);
}

static void on_ext_editor_exit(GPid pid, gint wait_status, gpointer userdata) {
    CsTextEditorState *st = userdata;
    g_spawn_close_pid(pid);
    st->ext_watch_id = 0;
    st->ext_running  = FALSE;

    if (st->closed) {
        text_editor_free(st);
        return;
    }

    adw_banner_set_revealed(st->banner, FALSE);
    gtk_text_view_set_editable(st->text_view, TRUE);
    gtk_widget_set_sensitive(st->btn_save, TRUE);
    gtk_widget_set_sensitive(st->btn_ext, TRUE);

    int ok = WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0;
    if (!ok) {
        if (st->ext_temp_path) {
            unlink(st->ext_temp_path);
            free(st->ext_temp_path);
            st->ext_temp_path = NULL;
        }
        cs_gtk_show_toast(st->ctx, "The external editor closed with an error; text was not changed.");
        return;
    }

    char *edited = cs_ops_read_text_file_alloc(st->ext_temp_path, 8U * 1024U * 1024U);
    unlink(st->ext_temp_path);
    free(st->ext_temp_path);
    st->ext_temp_path = NULL;

    if (!edited) {
        cs_gtk_show_toast(st->ctx, "Cannot save text: edited file is unreadable or too large.");
        return;
    }

    text_editor_commit(st, edited);
    free(edited);
}

static void on_text_ext_clicked(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsTextEditorState *st = userdata;
    if (!st || st->ext_running) return;

    const char *editor = getenv("VISUAL");
    if (!editor || !editor[0]) editor = getenv("EDITOR");
    if (!editor || !editor[0]) {
        cs_gtk_show_toast(st->ctx, "Set VISUAL or EDITOR to use an external editor.");
        return;
    }

    char *current = text_view_get_all_text(st->text_view);
    char *temp_path = cs_ops_write_text_to_temp_file_alloc(st->clip_id,
                                                           current ? current : "");
    g_free(current);
    if (!temp_path) {
        cs_gtk_show_toast(st->ctx, "Failed to create temporary file for external editor.");
        return;
    }

    wordexp_t words;
    memset(&words, 0, sizeof(words));
    int wr = wordexp(editor, &words, WRDE_NOCMD);
    if (wr != 0 || words.we_wordc == 0) {
        if (wr == 0) wordfree(&words);
        unlink(temp_path);
        free(temp_path);
        cs_gtk_show_toast(st->ctx, "VISUAL or EDITOR contains an invalid command.");
        return;
    }

    char **argv = g_new0(char *, words.we_wordc + 2);
    for (size_t i = 0; i < words.we_wordc; i++)
        argv[i] = words.we_wordv[i];
    argv[words.we_wordc] = temp_path;

    GPid pid = 0;
    GError *err = NULL;
    gboolean spawned = g_spawn_async(
        NULL, argv, NULL,
        G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
        NULL, NULL, &pid, &err);

    g_free(argv);
    wordfree(&words);

    if (!spawned) {
        g_clear_error(&err);
        unlink(temp_path);
        free(temp_path);
        cs_gtk_show_toast(st->ctx, "Could not launch the configured external editor.");
        return;
    }

    st->ext_temp_path = temp_path;
    st->ext_running   = TRUE;
    gtk_text_view_set_editable(st->text_view, FALSE);
    gtk_widget_set_sensitive(st->btn_save, FALSE);
    gtk_widget_set_sensitive(st->btn_ext, FALSE);
    adw_banner_set_revealed(st->banner, TRUE);

    st->ext_watch_id = g_child_watch_add(pid, on_ext_editor_exit, st);
}

static gboolean on_text_editor_key(GtkEventControllerKey *ctrl,
                                   guint keyval, guint keycode,
                                   GdkModifierType state, gpointer userdata) {
    (void)ctrl;
    (void)keycode;
    CsTextEditorState *st = userdata;
    gboolean mod_ctrl = (state & GDK_CONTROL_MASK) != 0;

    if (mod_ctrl && (keyval == GDK_KEY_s || keyval == GDK_KEY_S)) {
        on_text_save_clicked(NULL, st);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_e || keyval == GDK_KEY_E)) {
        on_text_ext_clicked(NULL, st);
        return TRUE;
    }
    return FALSE;
}

static void on_text_editor_closed(AdwDialog *dlg, gpointer userdata) {
    (void)dlg;
    CsTextEditorState *st = userdata;
    st->closed = TRUE;
    st->ctx->modal_open = FALSE;
    gtk_widget_grab_focus(st->ctx->search_active
                          ? GTK_WIDGET(st->ctx->search_entry)
                          : GTK_WIDGET(st->ctx->list_view));
    if (!st->ext_running)
        text_editor_free(st);
}

void cs_gtk_show_text_editor_dialog(CsGtkApp *ctx, int64_t clip_id) {
    if (!ctx || !ctx->window || ctx->modal_open) return;

    char *original = cs_core_get_text_alloc(&ctx->core, clip_id);
    if (!original) {
        cs_gtk_show_toast(ctx, "Cannot open text: item content is unavailable.");
        return;
    }

    CsTextEditorState *st = g_new0(CsTextEditorState, 1);
    st->ctx      = ctx;
    st->clip_id  = clip_id;
    st->original = original;

    AdwHeaderBar *hb = ADW_HEADER_BAR(adw_header_bar_new());
    adw_header_bar_set_show_end_title_buttons(hb, FALSE);
    adw_header_bar_set_show_start_title_buttons(hb, FALSE);

    char sub[64];
    snprintf(sub, sizeof(sub), "ID:%" PRId64 "  •  Ctrl+S Save  •  Ctrl+E External", clip_id);
    adw_header_bar_set_title_widget(
        hb, GTK_WIDGET(adw_window_title_new("Edit TEXT Item", sub)));

    GtkWidget *btn_cancel = gtk_button_new_with_label("Cancel");
    g_signal_connect(btn_cancel, "clicked", G_CALLBACK(on_text_cancel_clicked), st);
    adw_header_bar_pack_start(hb, btn_cancel);

    st->btn_save = gtk_button_new_with_label("Save");
    gtk_widget_add_css_class(st->btn_save, "suggested-action");
    g_signal_connect(st->btn_save, "clicked", G_CALLBACK(on_text_save_clicked), st);
    adw_header_bar_pack_end(hb, st->btn_save);

    const char *env_ed = getenv("VISUAL");
    if (!env_ed || !env_ed[0]) env_ed = getenv("EDITOR");
    st->btn_ext = gtk_button_new_from_icon_name("document-edit-symbolic");
    gtk_widget_set_tooltip_text(st->btn_ext,
                                (env_ed && env_ed[0])
                                    ? "Open in external VISUAL/EDITOR (Ctrl+E)"
                                    : "Set VISUAL or EDITOR to use an external editor");
    gtk_widget_set_sensitive(st->btn_ext, env_ed && env_ed[0]);
    g_signal_connect(st->btn_ext, "clicked", G_CALLBACK(on_text_ext_clicked), st);
    adw_header_bar_pack_end(hb, st->btn_ext);

    st->banner = ADW_BANNER(
        adw_banner_new("Editing in external editor… save and close it to update this clip."));
    adw_banner_set_revealed(st->banner, FALSE);

    st->text_view = GTK_TEXT_VIEW(gtk_text_view_new());
    gtk_text_view_set_monospace(st->text_view, TRUE);
    gtk_text_view_set_wrap_mode(st->text_view, GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_top_margin(st->text_view, 12);
    gtk_text_view_set_bottom_margin(st->text_view, 12);
    gtk_text_view_set_left_margin(st->text_view, 14);
    gtk_text_view_set_right_margin(st->text_view, 14);

    GtkTextBuffer *buf = gtk_text_view_get_buffer(st->text_view);
    if (g_utf8_validate(original, -1, NULL)) {
        gtk_text_buffer_set_text(buf, original, -1);
    } else {
        char *safe = g_utf8_make_valid(original, -1);
        gtk_text_buffer_set_text(buf, safe ? safe : "", -1);
        g_free(safe);
    }

    GtkWidget *scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled),
                                  GTK_WIDGET(st->text_view));

    AdwToolbarView *tv = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(tv, GTK_WIDGET(hb));
    adw_toolbar_view_add_top_bar(tv, GTK_WIDGET(st->banner));
    adw_toolbar_view_set_content(tv, scrolled);

    st->dlg = adw_dialog_new();
    adw_dialog_set_title(st->dlg, "Edit TEXT Item");
    adw_dialog_set_content_width(st->dlg, 760);
    adw_dialog_set_content_height(st->dlg, 520);
    adw_dialog_set_child(st->dlg, GTK_WIDGET(tv));

    GtkEventController *kctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(kctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(kctrl, "key-pressed", G_CALLBACK(on_text_editor_key), st);
    gtk_widget_add_controller(GTK_WIDGET(st->dlg), kctrl);

    ctx->modal_open = TRUE;
    g_signal_connect(st->dlg, "closed", G_CALLBACK(on_text_editor_closed), st);
    adw_dialog_present(st->dlg, GTK_WIDGET(ctx->window));
    gtk_widget_grab_focus(GTK_WIDGET(st->text_view));
}

/* =========================================================================
 * MULTI Dialog (URL MULTI & FILE/FOLDER MULTI) with Fuzzy Search (url: default)
 * ========================================================================= */

typedef struct {
    CsGtkApp          *ctx;
    AdwDialog         *dlg;
    AdwToastOverlay   *toast_overlay;
    AdwWindowTitle    *title_widget;
    GtkSearchBar      *search_bar;
    GtkSearchEntry    *search_entry;
    GtkListView       *list_view;
    GtkMultiSelection *selection;
    CsMultiListModel  *model;
    GtkLabel          *footer_detail;
    GtkLabel          *footer_right;

    int64_t            clip_id;
    int                is_url_list;
    int                clip_was_active;
    int                dialog_clip_type;
    char              *dialog_mime_type;

    char             **items;
    int                total_count;
    CsListMatch       *view_matches;
    int                view_count;

    gboolean           search_active;
    gboolean           submodal_open;
    gboolean           changed;
    gboolean           copied_new;
    int64_t            old_latest_id;

    guint              focus_pos;
    int                sel_anchor;
    gboolean           sel_range_active;
    int                restore_orig_idx;
    guint              restore_pos;
    gboolean           restore_valid;

    int                expiry_orig_idx;
    int64_t            expiry_stable_ms;
    int64_t            expiry_lookup_ms;
    int64_t            cursor_expires_at;
    guint              expiry_timer_id;
} CsMultiDialogState;

static void multi_show_toast(CsMultiDialogState *ms, const char *msg) {
    if (!ms || !ms->toast_overlay || !msg || !msg[0]) return;
    char *safe = g_utf8_validate(msg, -1, NULL) ? NULL : g_utf8_make_valid(msg, -1);
    AdwToast *t = adw_toast_new(safe ? safe : msg);
    g_free(safe);
    adw_toast_set_timeout(t, 3);
    adw_toast_overlay_add_toast(ms->toast_overlay, t);
}

static const char *multi_search_query(CsMultiDialogState *ms) {
    if (!ms || !ms->search_active || !ms->search_entry) return "";
    const char *q = gtk_editable_get_text(GTK_EDITABLE(ms->search_entry));
    return q ? q : "";
}

static gboolean multi_search_ready(CsMultiDialogState *ms) {
    return !ms->search_active || multi_search_query(ms)[0] != '\0';
}

static int multi_cur_orig_idx(CsMultiDialogState *ms) {
    if (!ms || ms->view_count <= 0 || (int)ms->focus_pos >= ms->view_count)
        return -1;
    return ms->view_matches[ms->focus_pos].index;
}

static guint multi_selected_count(CsMultiDialogState *ms) {
    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(ms->selection));
    guint n = (guint)gtk_bitset_get_size(bs);
    gtk_bitset_unref(bs);
    return n;
}

/* Build an original-indexed selection mask matching cs_ops_copy_multi_* APIs.
 * If only 1 row is selected, behaves like focused-item selection unless multiple
 * rows are explicitly selected (returns count of marked entries). */
static int *multi_build_orig_sel_mask(CsMultiDialogState *ms, int *out_sel_count) {
    if (out_sel_count) *out_sel_count = 0;
    int *mask = g_new0(int, ms->total_count > 0 ? ms->total_count : 1);

    GtkBitset *bs = gtk_selection_model_get_selection(GTK_SELECTION_MODEL(ms->selection));
    guint n = (guint)gtk_bitset_get_size(bs);
    int marked = 0;
    if (n > 1) {
        for (guint i = 0; i < n; i++) {
            guint pos = gtk_bitset_get_nth(bs, i);
            if ((int)pos < ms->view_count) {
                int orig = ms->view_matches[pos].index;
                if (orig >= 0 && orig < ms->total_count && !mask[orig]) {
                    mask[orig] = 1;
                    marked++;
                }
            }
        }
    }
    gtk_bitset_unref(bs);
    if (out_sel_count) *out_sel_count = marked;
    return mask;
}

static void multi_select_single(CsMultiDialogState *ms, guint pos, gboolean scroll) {
    if (!ms || ms->view_count <= 0) return;
    if ((int)pos >= ms->view_count) pos = (guint)(ms->view_count - 1);

    gboolean already_unique =
        (multi_selected_count(ms) == 1 &&
         gtk_selection_model_is_selected(GTK_SELECTION_MODEL(ms->selection), pos));
    gboolean pos_changed = (ms->focus_pos != pos);

    ms->focus_pos        = pos;
    ms->sel_anchor       = (int)pos;
    ms->sel_range_active = FALSE;

    if (!already_unique)
        gtk_selection_model_select_item(GTK_SELECTION_MODEL(ms->selection), pos, TRUE);
    if (scroll && (pos_changed || !already_unique))
        gtk_list_view_scroll_to(ms->list_view, pos, GTK_LIST_SCROLL_NONE, NULL);
}

static void multi_extend_range(CsMultiDialogState *ms, guint target) {
    if (!ms || ms->view_count <= 0) return;
    if ((int)target >= ms->view_count) target = (guint)(ms->view_count - 1);
    if (!ms->sel_range_active) {
        ms->sel_anchor = (int)ms->focus_pos;
        ms->sel_range_active = TRUE;
    }
    guint lo = (guint)ms->sel_anchor < target ? (guint)ms->sel_anchor : target;
    guint hi = (guint)ms->sel_anchor < target ? target : (guint)ms->sel_anchor;
    ms->focus_pos = target;
    gtk_selection_model_select_range(GTK_SELECTION_MODEL(ms->selection),
                                     lo, hi - lo + 1, TRUE);
    gtk_list_view_scroll_to(ms->list_view, target, GTK_LIST_SCROLL_NONE, NULL);
}

static void multi_update_header_and_footer(CsMultiDialogState *ms) {
    char sub[96];
    if (ms->search_active)
        snprintf(sub, sizeof(sub), "%d/%d items", ms->view_count, ms->total_count);
    else
        snprintf(sub, sizeof(sub), "%d items", ms->total_count);
    adw_window_title_set_subtitle(ms->title_widget, sub);

    const char *lbl = (!ms->is_url_list &&
                       cs_ops_multi_paths_all_missing(ms->items, ms->total_count))
        ? "MISSING"
        : cs_type_label(ms->dialog_clip_type >= 0 ? ms->dialog_clip_type : CS_TYPE_MULTI);
    char det[256];
    snprintf(det, sizeof(det), "ID:%" PRId64 "  |  %s  |  %s",
             ms->clip_id, lbl,
             (ms->dialog_mime_type && ms->dialog_mime_type[0]) ? ms->dialog_mime_type : "—");
    cs_gtk_set_label_utf8(ms->footer_detail, det);

    gtk_widget_remove_css_class(GTK_WIDGET(ms->footer_right), "cs-footer-sel");
    gtk_widget_remove_css_class(GTK_WIDGET(ms->footer_right), "cs-footer-expiry");

    guint sel_n = multi_selected_count(ms);
    char rbuf[96] = {0};
    if (sel_n > 1) {
        snprintf(rbuf, sizeof(rbuf), "[%u items selected]", sel_n);
        gtk_widget_add_css_class(GTK_WIDGET(ms->footer_right), "cs-footer-sel");
    } else if (ms->is_url_list && ms->cursor_expires_at > 0) {
        cs_gtk_format_expiry(ms->cursor_expires_at, rbuf, sizeof(rbuf));
        gtk_widget_add_css_class(GTK_WIDGET(ms->footer_right), "cs-footer-expiry");
    } else if (ms->view_count > 0 && multi_search_ready(ms)) {
        snprintf(rbuf, sizeof(rbuf), "%u / %d", ms->focus_pos + 1, ms->view_count);
    }
    gtk_label_set_text(ms->footer_right, rbuf);
}

static void multi_rebuild_view(CsMultiDialogState *ms, gboolean reset_focus) {
    if (!ms->search_active) {
        for (int i = 0; i < ms->total_count; i++) {
            ms->view_matches[i].index       = i;
            ms->view_matches[i].fuzzy_score = 1;
            ms->view_matches[i].match_count = 0;
        }
        ms->view_count = ms->total_count;
    } else {
        ms->view_count = cs_fuzzy_filter_strings(
            (const char *const *)ms->items, ms->total_count,
            multi_search_query(ms), ms->is_url_list,
            ms->view_matches, ms->total_count);
    }

    cs_multi_list_model_update(ms->model, ms->items, ms->total_count,
                               ms->view_matches, ms->view_count);

    ms->expiry_orig_idx   = -1;
    ms->cursor_expires_at = 0;

    if (ms->view_count <= 0) {
        ms->focus_pos = 0;
        gtk_selection_model_unselect_all(GTK_SELECTION_MODEL(ms->selection));
    } else if (reset_focus) {
        multi_select_single(ms, 0, TRUE);
    } else {
        guint pos = ms->focus_pos;
        if ((int)pos >= ms->view_count) pos = (guint)(ms->view_count - 1);
        multi_select_single(ms, pos, FALSE);
    }

    multi_update_header_and_footer(ms);
}

static void multi_enter_search(CsMultiDialogState *ms) {
    if (!ms->search_active) {
        ms->restore_valid    = TRUE;
        ms->restore_pos      = ms->focus_pos;
        ms->restore_orig_idx = multi_cur_orig_idx(ms);
    }
    ms->search_active = TRUE;
    gtk_search_bar_set_search_mode(ms->search_bar, TRUE);
    /* URL MULTI pre-fills "url:" by default, identical to the TUI! */
    gtk_editable_set_text(GTK_EDITABLE(ms->search_entry),
                          ms->is_url_list ? "url:" : "");
    gtk_widget_grab_focus(GTK_WIDGET(ms->search_entry));
    gtk_editable_set_position(GTK_EDITABLE(ms->search_entry), -1);
    multi_rebuild_view(ms, TRUE);
}

static void multi_exit_search(CsMultiDialogState *ms) {
    ms->search_active = FALSE;
    gtk_editable_set_text(GTK_EDITABLE(ms->search_entry), "");
    gtk_search_bar_set_search_mode(ms->search_bar, FALSE);
    multi_rebuild_view(ms, FALSE);

    if (ms->restore_valid && ms->view_count > 0) {
        int target = (ms->restore_orig_idx >= 0 && ms->restore_orig_idx < ms->view_count)
            ? ms->restore_orig_idx : (int)ms->restore_pos;
        if (target < 0) target = 0;
        if (target >= ms->view_count) target = ms->view_count - 1;
        multi_select_single(ms, (guint)target, TRUE);
    }
    ms->restore_valid    = FALSE;
    ms->restore_orig_idx = -1;
    gtk_widget_grab_focus(GTK_WIDGET(ms->list_view));
    multi_update_header_and_footer(ms);
}

static void multi_do_copy(CsMultiDialogState *ms) {
    if (!multi_search_ready(ms)) return;
    int orig = multi_cur_orig_idx(ms);
    int sel_n = 0;
    int *mask = multi_build_orig_sel_mask(ms, &sel_n);
    if (sel_n == 0 && (orig < 0 || orig >= ms->total_count)) {
        g_free(mask);
        return;
    }

    int copied = 0, missing = 0;
    int64_t old_latest = cs_core_get_latest_clip_id(&ms->ctx->core);
    int ok = ms->is_url_list
        ? cs_ops_copy_multi_urls(&ms->ctx->core, ms->items, ms->total_count,
                                 mask, orig, &copied)
        : cs_ops_copy_multi_paths(&ms->ctx->core, ms->items, ms->total_count,
                                  mask, orig, &copied, &missing);
    g_free(mask);

    if (ok) {
        ms->changed       = TRUE;
        ms->copied_new    = TRUE;
        ms->old_latest_id = old_latest;
        if (copied > 1) {
            char msg[80];
            snprintf(msg, sizeof(msg), "Copied %d selected items to clipboard.", copied);
            cs_gtk_show_toast(ms->ctx, msg);
        } else {
            cs_gtk_show_toast(ms->ctx, "Copied item to clipboard.");
        }
        adw_dialog_close(ms->dlg);
    } else if (!ms->is_url_list && missing > 0) {
        multi_show_toast(ms, sel_n > 0
                         ? "Cannot copy: one or more selected items no longer exist."
                         : "Cannot copy: item no longer exists.");
    } else {
        multi_show_toast(ms, "Could not copy item to clipboard.");
    }
}

static void multi_do_open(CsMultiDialogState *ms) {
    int orig = multi_cur_orig_idx(ms);
    int sel_n = 0;
    int *mask = multi_build_orig_sel_mask(ms, &sel_n);
    if (sel_n == 0 && (orig < 0 || orig >= ms->total_count)) {
        g_free(mask);
        return;
    }

    int requested = sel_n > 0 ? sel_n : 1;
    int opened = 0;
    int rc = cs_ops_multi_open_items(&ms->ctx->core, ms->items, ms->total_count,
                                     mask, orig, ms->is_url_list, &opened);
    g_free(mask);

    if (rc == 1) {
        if (sel_n > 0 && ms->view_count > 0)
            multi_select_single(ms, ms->focus_pos, FALSE);
        if (opened > 1) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Opened %d items.", opened);
            multi_show_toast(ms, msg);
        } else {
            multi_show_toast(ms, ms->is_url_list
                             ? "Opened URL with default browser."
                             : "Opened item with default application.");
        }
    } else if (rc == 0) {
        multi_show_toast(ms, ms->is_url_list
                         ? "Cannot open selection: one or more URLs are invalid."
                         : "Cannot open selection: one or more items no longer exist.");
    } else if (rc == -2) {
        multi_show_toast(ms, "Cannot open: xdg-open is not installed.");
    } else if (opened > 0) {
        char msg[80];
        snprintf(msg, sizeof(msg), "Opened %d of %d items; selection kept.",
                 opened, requested);
        multi_show_toast(ms, msg);
    } else {
        multi_show_toast(ms, ms->is_url_list
                         ? "Cannot open URL: no associated application."
                         : "Cannot open: no associated application.");
    }
}

typedef struct {
    CsMultiDialogState *ms;
    int                *mask;
    int                 sel_n;
    int                 orig_idx;
} CsMultiDelReq;

static void on_multi_delete_confirm(GObject *source, GAsyncResult *res, gpointer userdata) {
    CsMultiDelReq *req = userdata;
    CsMultiDialogState *ms = req->ms;
    const char *choice = adw_alert_dialog_choose_finish(ADW_ALERT_DIALOG(source), res);
    ms->submodal_open = FALSE;

    if (g_strcmp0(choice, "delete") == 0) {
        if (req->sel_n > 0) {
            for (int i = ms->total_count - 1; i >= 0; i--) {
                if (req->mask[i]) {
                    if (ms->restore_valid) {
                        if (i < ms->restore_orig_idx) ms->restore_orig_idx--;
                        else if (i == ms->restore_orig_idx) ms->restore_orig_idx = -1;
                    }
                    cs_ops_remove_string_from_list(ms->items, &ms->total_count, i);
                }
            }
        } else if (req->orig_idx >= 0 && req->orig_idx < ms->total_count) {
            if (ms->restore_valid) {
                if (req->orig_idx < ms->restore_orig_idx) ms->restore_orig_idx--;
                else if (req->orig_idx == ms->restore_orig_idx) ms->restore_orig_idx = -1;
            }
            cs_ops_remove_string_from_list(ms->items, &ms->total_count, req->orig_idx);
        }

        int ok = ms->is_url_list
            ? cs_ops_update_url_clip_items(&ms->ctx->core, ms->clip_id,
                                           ms->items, ms->total_count)
            : cs_ops_update_file_clip_paths(&ms->ctx->core, ms->clip_id,
                                            ms->items, ms->total_count);
        if (ok) {
            ms->changed = TRUE;
            ms->dialog_clip_type = cs_core_get_type(&ms->ctx->core, ms->clip_id);
            free(ms->dialog_mime_type);
            ms->dialog_mime_type = cs_core_get_mime_type_alloc(&ms->ctx->core, ms->clip_id);

            if (ms->clip_was_active) {
                if (ms->total_count > 0 && ms->dialog_clip_type >= 0) {
                    cs_core_clipboard_set(&ms->ctx->core, ms->clip_id,
                                          ms->dialog_clip_type,
                                          ms->dialog_mime_type ? ms->dialog_mime_type : "");
                } else {
                    cs_core_sync_clipboard_with_previous_active(&ms->ctx->core);
                }
            }

            char msg[64];
            if (req->sel_n > 0)
                snprintf(msg, sizeof(msg), "Deleted %d selected items.", req->sel_n);
            else
                snprintf(msg, sizeof(msg), "Deleted item.");

            if (ms->total_count <= 1) {
                cs_gtk_show_toast(ms->ctx, msg);
                g_free(req->mask);
                g_free(req);
                adw_dialog_close(ms->dlg);
                return;
            }
            multi_rebuild_view(ms, FALSE);
            multi_show_toast(ms, msg);
        } else {
            multi_show_toast(ms, "Could not update clipboard item.");
        }
    }

    g_free(req->mask);
    g_free(req);
    gtk_widget_grab_focus(ms->search_active
                          ? GTK_WIDGET(ms->search_entry)
                          : GTK_WIDGET(ms->list_view));
}

static void multi_do_delete(CsMultiDialogState *ms) {
    if (!multi_search_ready(ms)) return;
    int orig = multi_cur_orig_idx(ms);
    int sel_n = 0;
    int *mask = multi_build_orig_sel_mask(ms, &sel_n);
    if (sel_n == 0 && (orig < 0 || orig >= ms->total_count)) {
        g_free(mask);
        return;
    }

    if (cs_core_clip_is_pinned(&ms->ctx->core, ms->clip_id)) {
        g_free(mask);
        multi_show_toast(ms, "This MULTI item is pinned. Unpin it before editing.");
        return;
    }

    if (sel_n > 0) {
        if (cs_ops_multi_selection_contains_pinned(&ms->ctx->core, ms->items,
                                                   ms->total_count, mask,
                                                   ms->is_url_list)) {
            g_free(mask);
            multi_show_toast(ms, "Selection contains pinned items. Unpin them first.");
            return;
        }
    } else if (cs_ops_multi_entry_is_pinned(&ms->ctx->core, ms->items[orig],
                                            ms->is_url_list)) {
        g_free(mask);
        multi_show_toast(ms, "This item is pinned. Unpin it first.");
        return;
    }

    CsMultiDelReq *req = g_new0(CsMultiDelReq, 1);
    req->ms       = ms;
    req->mask     = mask;
    req->sel_n    = sel_n;
    req->orig_idx = orig;

    char heading[64];
    char *body = NULL;
    if (sel_n > 0) {
        snprintf(heading, sizeof(heading), "Delete %d selected items?", sel_n);
        body = g_strdup("This action cannot be undone.");
    } else {
        snprintf(heading, sizeof(heading), "Delete item #%u?", ms->focus_pos + 1);
        body = cs_gtk_utf8_trunc_dup(ms->items[orig], 180);
    }

    AdwAlertDialog *ad = ADW_ALERT_DIALOG(adw_alert_dialog_new(heading, body));
    g_free(body);
    adw_alert_dialog_add_responses(ad, "cancel", "Cancel", "delete", "Delete", NULL);
    adw_alert_dialog_set_response_appearance(ad, "delete", ADW_RESPONSE_DESTRUCTIVE);
    adw_alert_dialog_set_default_response(ad, "delete");
    adw_alert_dialog_set_close_response(ad, "cancel");

    ms->submodal_open = TRUE;
    adw_alert_dialog_choose(ad, GTK_WIDGET(ms->dlg), NULL,
                            on_multi_delete_confirm, req);
}

static void multi_do_inline_ipc(CsMultiDialogState *ms, CsShareOperation op) {
    if (!multi_search_ready(ms)) return;
    if (!ms->is_url_list) {
        multi_show_toast(ms, op == CS_SHARE_OP_QR_INLINE
                         ? "QR codes are not available for FILE/FOLDER MULTI items."
                         : "Sharing is not available for FILE/FOLDER MULTI items.");
        return;
    }
    int orig = multi_cur_orig_idx(ms);
    if (orig < 0 || orig >= ms->total_count) return;

    if (multi_selected_count(ms) > 1)
        multi_select_single(ms, ms->focus_pos, FALSE);

    CsShareReply reply;
    memset(&reply, 0, sizeof(reply));
    if (!cs_ipc_send_inline_url_request(op, ms->items[orig], &reply)) {
        multi_show_toast(ms, "Background service unavailable. Is the daemon running?");
    } else if (reply.code == CS_SHARE_REPLY_ACCEPTED) {
        multi_show_toast(ms, op == CS_SHARE_OP_QR_INLINE
                         ? "Generating SVG QR code for this URL..."
                         : "Shortening this URL in background...");
    } else if (reply.message[0]) {
        multi_show_toast(ms, reply.message);
    } else {
        multi_show_toast(ms, "Request was rejected.");
    }
}

/* Row factory for MULTI ListView */
typedef struct {
    CsMultiDialogState *ms;
    GtkWidget          *box;
    GtkLabel           *num_label;
    GtkLabel           *badge_label;
    GtkLabel           *text_label;
    GtkPicture         *thumb_picture;
    GCancellable       *thumb_cancel;
    char               *bound_path;
    CsMultiRowItem     *bound_item;
    gulong              changed_handler_id;
    char                badge_class[32];
} CsMultiRowWidgets;

static void multi_row_widgets_free(gpointer data) {
    CsMultiRowWidgets *rw = data;
    if (!rw) return;
    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
        rw->bound_item = NULL;
    }
    if (rw->thumb_cancel) {
        g_cancellable_cancel(rw->thumb_cancel);
        g_clear_object(&rw->thumb_cancel);
    }
    g_free(rw->bound_path);
    g_free(rw);
}

static void on_multi_row_thumb_loaded(const char *path, GdkTexture *texture,
                                      gpointer userdata) {
    CsMultiRowWidgets *rw = userdata;
    if (!rw || !rw->bound_path || !path || strcmp(rw->bound_path, path) != 0)
        return;
    if (texture) {
        gtk_picture_set_paintable(rw->thumb_picture, GDK_PAINTABLE(texture));
        gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), TRUE);
    } else {
        gtk_picture_set_paintable(rw->thumb_picture, NULL);
        gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
    }
}

static void multi_row_widgets_refresh(CsMultiDialogState *ms,
                                      CsMultiRowWidgets *rw,
                                      CsMultiRowItem *item) {
    if (!ms || !rw || !item) return;

    const char *text = cs_multi_row_item_get_text(item);
    const CsListMatch *m = cs_multi_row_item_get_match(item);

    char nbuf[16];
    snprintf(nbuf, sizeof(nbuf), "%u", cs_multi_row_item_get_position(item) + 1);
    gtk_label_set_text(rw->num_label, nbuf);

    int ptype = ms->is_url_list ? CS_TYPE_URL : cs_ops_path_type_from_path(text);
    const char *kind = ms->is_url_list           ? "URL" :
                       (ptype == CS_TYPE_FOLDER) ? "FOLDER" :
                       (ptype == CS_TYPE_FILE)   ? "FILE" : "MISSING";
    const char *cls  = ms->is_url_list           ? "cs-badge-url" :
                       (ptype == CS_TYPE_FOLDER) ? "cs-badge-folder" :
                       (ptype == CS_TYPE_FILE)   ? "cs-badge-file" : "cs-badge-missing";

    if (strcmp(rw->badge_class, cls) != 0) {
        if (rw->badge_class[0])
            gtk_widget_remove_css_class(GTK_WIDGET(rw->badge_label), rw->badge_class);
        gtk_widget_add_css_class(GTK_WIDGET(rw->badge_label), cls);
        snprintf(rw->badge_class, sizeof(rw->badge_class), "%s", cls);
    }
    gtk_label_set_text(rw->badge_label, kind);

    cs_gtk_set_label_utf8_highlighted(
        rw->text_label, text,
        (ms->search_active && m && m->match_count > 0) ? m->match_pos : NULL,
        (ms->search_active && m && m->match_count > 0) ? m->match_len : NULL,
        (ms->search_active && m && m->match_count > 0) ? m->match_count : 0);

    if (!ms->is_url_list && ptype == CS_TYPE_FILE && text && text[0] &&
        ms->ctx && ms->ctx->thumb_cache) {
        gboolean same_path = (rw->bound_path && strcmp(rw->bound_path, text) == 0);
        if (!same_path) {
            g_free(rw->bound_path);
            rw->bound_path = g_strdup(text);
            if (rw->thumb_cancel) {
                g_cancellable_cancel(rw->thumb_cancel);
                g_clear_object(&rw->thumb_cancel);
            }
            GdkTexture *cached = NULL;
            if (cs_thumb_cache_lookup_file(ms->ctx->thumb_cache, text, &cached)) {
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
                cs_thumb_cache_load_file_async(ms->ctx->thumb_cache, text,
                                               rw->thumb_cancel,
                                               on_multi_row_thumb_loaded, rw);
            }
        }
    } else {
        g_clear_pointer(&rw->bound_path, g_free);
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

static void on_multi_row_item_changed(CsMultiRowItem *item, gpointer userdata) {
    CsMultiRowWidgets *rw = userdata;
    if (!rw || !rw->ms || rw->bound_item != item) return;
    multi_row_widgets_refresh(rw->ms, rw, item);
}

static void on_multi_row_setup(GtkSignalListItemFactory *factory,
                               GtkListItem *list_item, gpointer userdata) {
    (void)factory;
    CsMultiRowWidgets *rw = g_new0(CsMultiRowWidgets, 1);
    rw->ms = userdata;

    rw->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(rw->box, "cs-row");

    rw->num_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->num_label), "cs-num");
    gtk_label_set_width_chars(rw->num_label, 4);
    gtk_label_set_xalign(rw->num_label, 1.0f);

    rw->badge_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->badge_label), "cs-badge");
    gtk_label_set_width_chars(rw->badge_label, 7);
    gtk_label_set_xalign(rw->badge_label, 0.5f);

    rw->text_label = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(rw->text_label), "cs-preview");
    gtk_widget_set_hexpand(GTK_WIDGET(rw->text_label), TRUE);
    gtk_label_set_xalign(rw->text_label, 0.0f);
    gtk_label_set_single_line_mode(rw->text_label, TRUE);
    gtk_label_set_ellipsize(rw->text_label, PANGO_ELLIPSIZE_END);

    rw->thumb_picture = GTK_PICTURE(gtk_picture_new());
    gtk_widget_add_css_class(GTK_WIDGET(rw->thumb_picture), "cs-thumb");
    gtk_widget_set_size_request(GTK_WIDGET(rw->thumb_picture),
                                CS_GTK_THUMB_W, CS_GTK_THUMB_H);
    gtk_picture_set_content_fit(rw->thumb_picture, GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(rw->thumb_picture, TRUE);
    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);

    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->num_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->badge_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->text_label));
    gtk_box_append(GTK_BOX(rw->box), GTK_WIDGET(rw->thumb_picture));

    g_object_set_data_full(G_OBJECT(rw->box), "cs-multi-rw", rw, multi_row_widgets_free);
    gtk_list_item_set_child(list_item, rw->box);
}

static void on_multi_row_bind(GtkSignalListItemFactory *factory,
                              GtkListItem *list_item, gpointer userdata) {
    (void)factory;
    CsMultiDialogState *ms = userdata;
    GtkWidget *box = gtk_list_item_get_child(list_item);
    CsMultiRowWidgets *rw = g_object_get_data(G_OBJECT(box), "cs-multi-rw");
    CsMultiRowItem *item = CS_MULTI_ROW_ITEM(gtk_list_item_get_item(list_item));
    if (!rw || !item) return;

    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
    }
    rw->bound_item = item;
    rw->changed_handler_id = g_signal_connect(item, "changed",
                                              G_CALLBACK(on_multi_row_item_changed), rw);
    multi_row_widgets_refresh(ms, rw, item);
}

static void on_multi_row_unbind(GtkSignalListItemFactory *factory,
                                GtkListItem *list_item, gpointer userdata) {
    (void)factory;
    (void)userdata;
    GtkWidget *box = gtk_list_item_get_child(list_item);
    CsMultiRowWidgets *rw = g_object_get_data(G_OBJECT(box), "cs-multi-rw");
    if (!rw) return;
    if (rw->bound_item && rw->changed_handler_id) {
        g_signal_handler_disconnect(rw->bound_item, rw->changed_handler_id);
        rw->changed_handler_id = 0;
    }
    rw->bound_item = NULL;
    g_clear_pointer(&rw->bound_path, g_free);
    if (rw->thumb_cancel) {
        g_cancellable_cancel(rw->thumb_cancel);
        g_clear_object(&rw->thumb_cancel);
    }
    gtk_picture_set_paintable(rw->thumb_picture, NULL);
    gtk_widget_set_visible(GTK_WIDGET(rw->thumb_picture), FALSE);
}

static gboolean on_multi_expiry_tick(gpointer userdata) {
    CsMultiDialogState *ms = userdata;
    if (!ms->is_url_list) return G_SOURCE_REMOVE;

    int64_t now_ms = cs_monotonic_ms();
    int orig = multi_search_ready(ms) ? multi_cur_orig_idx(ms) : -1;
    if (orig != ms->expiry_orig_idx) {
        ms->expiry_orig_idx   = orig;
        ms->expiry_stable_ms  = now_ms;
        ms->cursor_expires_at = 0;
        multi_update_header_and_footer(ms);
        return G_SOURCE_CONTINUE;
    }

    if (orig >= 0 && orig < ms->total_count &&
        now_ms - ms->expiry_stable_ms >= CS_GTK_DETAIL_MS &&
        (ms->expiry_lookup_ms == 0 || now_ms - ms->expiry_lookup_ms >= 1000)) {
        ms->cursor_expires_at = cs_core_get_generated_url_expires_at(
            &ms->ctx->core, ms->items[orig]);
        ms->expiry_lookup_ms = now_ms;
        multi_update_header_and_footer(ms);
    }
    return G_SOURCE_CONTINUE;
}

static void on_multi_search_changed(GtkSearchEntry *entry, gpointer userdata) {
    (void)entry;
    multi_rebuild_view(userdata, TRUE);
}

static void on_multi_search_bar_notify(GObject *obj, GParamSpec *pspec, gpointer userdata) {
    (void)pspec;
    CsMultiDialogState *ms = userdata;
    if (!gtk_search_bar_get_search_mode(GTK_SEARCH_BAR(obj)) && ms->search_active)
        multi_exit_search(ms);
}

static void on_multi_selection_changed(GtkSelectionModel *model, guint pos,
                                       guint n_items, gpointer userdata) {
    (void)pos;
    (void)n_items;
    CsMultiDialogState *ms = userdata;
    GtkBitset *bs = gtk_selection_model_get_selection(model);
    if (gtk_bitset_get_size(bs) == 1) {
        ms->focus_pos        = gtk_bitset_get_nth(bs, 0);
        ms->sel_anchor       = (int)ms->focus_pos;
        ms->sel_range_active = FALSE;
    }
    gtk_bitset_unref(bs);
    ms->expiry_lookup_ms = 0;
    multi_update_header_and_footer(ms);
}

static void on_multi_activate(GtkListView *lv, guint position, gpointer userdata) {
    (void)lv;
    CsMultiDialogState *ms = userdata;
    multi_select_single(ms, position, FALSE);
    multi_do_copy(ms);
}

static gboolean on_multi_key_pressed(GtkEventControllerKey *ctrl,
                                     guint keyval, guint keycode,
                                     GdkModifierType state, gpointer userdata) {
    (void)ctrl;
    (void)keycode;
    CsMultiDialogState *ms = userdata;
    if (ms->submodal_open) return FALSE;

    gboolean mod_ctrl  = (state & GDK_CONTROL_MASK) != 0;
    gboolean mod_shift = (state & GDK_SHIFT_MASK) != 0;
    gboolean mod_alt   = (state & GDK_ALT_MASK) != 0;

    if (mod_ctrl && (keyval == GDK_KEY_question || keyval == GDK_KEY_slash ||
                     keyval == GDK_KEY_underscore)) {
        CsGtkHelpContext hc = ms->search_active
            ? (ms->is_url_list ? CS_GTK_HELP_MULTI_URL_SEARCH : CS_GTK_HELP_MULTI_FILES_SEARCH)
            : (ms->is_url_list ? CS_GTK_HELP_MULTI_URL        : CS_GTK_HELP_MULTI_FILES);
        cs_gtk_show_help_dialog(ms->ctx, GTK_WIDGET(ms->dlg), hc);
        return TRUE;
    }

    if (ms->search_active) {
        if (keyval == GDK_KEY_Escape) {
            if (multi_selected_count(ms) > 1)
                multi_select_single(ms, ms->focus_pos, FALSE);
            else
                multi_exit_search(ms);
            return TRUE;
        }
        if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
            multi_do_copy(ms);
            return TRUE;
        }
        if (keyval == GDK_KEY_Up || (mod_ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_P))) {
            if (multi_search_ready(ms) && ms->focus_pos > 0) {
                if (mod_shift && keyval == GDK_KEY_Up) multi_extend_range(ms, ms->focus_pos - 1);
                else                                   multi_select_single(ms, ms->focus_pos - 1, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Down || (mod_ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_N))) {
            if (multi_search_ready(ms) && (int)(ms->focus_pos + 1) < ms->view_count) {
                if (mod_shift && keyval == GDK_KEY_Down) multi_extend_range(ms, ms->focus_pos + 1);
                else                                     multi_select_single(ms, ms->focus_pos + 1, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Page_Up) {
            if (multi_search_ready(ms)) {
                guint t = ms->focus_pos > 10 ? ms->focus_pos - 10 : 0;
                if (mod_shift) multi_extend_range(ms, t);
                else           multi_select_single(ms, t, TRUE);
            }
            return TRUE;
        }
        if (keyval == GDK_KEY_Page_Down) {
            if (multi_search_ready(ms) && ms->view_count > 0) {
                guint maxp = (guint)(ms->view_count - 1);
                guint t = ms->focus_pos + 10 <= maxp ? ms->focus_pos + 10 : maxp;
                if (mod_shift) multi_extend_range(ms, t);
                else           multi_select_single(ms, t, TRUE);
            }
            return TRUE;
        }
        if (mod_shift && keyval == GDK_KEY_Home) {
            if (multi_search_ready(ms)) multi_extend_range(ms, 0);
            return TRUE;
        }
        if (mod_shift && keyval == GDK_KEY_End) {
            if (multi_search_ready(ms) && ms->view_count > 0)
                multi_extend_range(ms, (guint)(ms->view_count - 1));
            return TRUE;
        }
        if (keyval == GDK_KEY_Delete && !mod_ctrl && !mod_shift) {
            multi_do_delete(ms);
            return TRUE;
        }
        if (mod_ctrl && (keyval == GDK_KEY_g || keyval == GDK_KEY_G)) {
            multi_do_inline_ipc(ms, CS_SHARE_OP_GENERATE_INLINE);
            return TRUE;
        }
        if (mod_ctrl && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
            multi_do_inline_ipc(ms, CS_SHARE_OP_QR_INLINE);
            return TRUE;
        }
        return FALSE;
    }

    /* Normal MULTI mode */
    if ((!mod_ctrl && !mod_alt && keyval == GDK_KEY_slash) ||
        (mod_ctrl && (keyval == GDK_KEY_f || keyval == GDK_KEY_F))) {
        multi_enter_search(ms);
        return TRUE;
    }
    if (keyval == GDK_KEY_Up ||
        (!mod_ctrl && !mod_alt && keyval == GDK_KEY_p) ||
        (mod_ctrl && (keyval == GDK_KEY_p || keyval == GDK_KEY_P))) {
        if (ms->focus_pos > 0) {
            if (mod_shift && keyval == GDK_KEY_Up) multi_extend_range(ms, ms->focus_pos - 1);
            else                                   multi_select_single(ms, ms->focus_pos - 1, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Down ||
        (!mod_ctrl && !mod_alt && keyval == GDK_KEY_n) ||
        (mod_ctrl && (keyval == GDK_KEY_n || keyval == GDK_KEY_N))) {
        if ((int)(ms->focus_pos + 1) < ms->view_count) {
            if (mod_shift && keyval == GDK_KEY_Down) multi_extend_range(ms, ms->focus_pos + 1);
            else                                     multi_select_single(ms, ms->focus_pos + 1, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Page_Up) {
        guint t = ms->focus_pos > 10 ? ms->focus_pos - 10 : 0;
        if (mod_shift) multi_extend_range(ms, t);
        else           multi_select_single(ms, t, TRUE);
        return TRUE;
    }
    if (keyval == GDK_KEY_Page_Down) {
        if (ms->view_count > 0) {
            guint maxp = (guint)(ms->view_count - 1);
            guint t = ms->focus_pos + 10 <= maxp ? ms->focus_pos + 10 : maxp;
            if (mod_shift) multi_extend_range(ms, t);
            else           multi_select_single(ms, t, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Home) {
        if (mod_shift) multi_extend_range(ms, 0);
        else           multi_select_single(ms, 0, TRUE);
        return TRUE;
    }
    if (keyval == GDK_KEY_End) {
        if (ms->view_count > 0) {
            guint maxp = (guint)(ms->view_count - 1);
            if (mod_shift) multi_extend_range(ms, maxp);
            else           multi_select_single(ms, maxp, TRUE);
        }
        return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        multi_do_copy(ms);
        return TRUE;
    }
    if (!mod_ctrl && !mod_alt && keyval == GDK_KEY_space) {
        multi_do_open(ms);
        return TRUE;
    }
    if (keyval == GDK_KEY_Delete || keyval == GDK_KEY_BackSpace) {
        multi_do_delete(ms);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_g || keyval == GDK_KEY_G)) {
        multi_do_inline_ipc(ms, CS_SHARE_OP_GENERATE_INLINE);
        return TRUE;
    }
    if (mod_ctrl && (keyval == GDK_KEY_r || keyval == GDK_KEY_R)) {
        multi_do_inline_ipc(ms, CS_SHARE_OP_QR_INLINE);
        return TRUE;
    }
    if (keyval == GDK_KEY_Escape) {
        if (multi_selected_count(ms) > 1) {
            multi_select_single(ms, ms->focus_pos, FALSE);
            return TRUE;
        }
        adw_dialog_close(ms->dlg);
        return TRUE;
    }
    return FALSE;
}

static void on_multi_btn_search(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsMultiDialogState *ms = userdata;
    if (ms->search_active) multi_exit_search(ms);
    else                   multi_enter_search(ms);
}

static void on_multi_btn_help(GtkButton *btn, gpointer userdata) {
    (void)btn;
    CsMultiDialogState *ms = userdata;
    CsGtkHelpContext hc = ms->search_active
        ? (ms->is_url_list ? CS_GTK_HELP_MULTI_URL_SEARCH : CS_GTK_HELP_MULTI_FILES_SEARCH)
        : (ms->is_url_list ? CS_GTK_HELP_MULTI_URL        : CS_GTK_HELP_MULTI_FILES);
    cs_gtk_show_help_dialog(ms->ctx, GTK_WIDGET(ms->dlg), hc);
}

static void on_multi_dialog_closed(AdwDialog *dlg, gpointer userdata) {
    (void)dlg;
    CsMultiDialogState *ms = userdata;
    CsGtkApp *ctx = ms->ctx;

    if (ms->expiry_timer_id != 0) {
        g_source_remove(ms->expiry_timer_id);
        ms->expiry_timer_id = 0;
    }

    gboolean changed    = ms->changed;
    gboolean copied_new = ms->copied_new;
    int64_t  old_latest = ms->old_latest_id;

    cs_ops_free_string_list(ms->items, ms->total_count);
    free(ms->dialog_mime_type);
    g_free(ms->view_matches);
    g_clear_object(&ms->model);
    g_clear_object(&ms->selection);
    g_free(ms);

    ctx->modal_open = FALSE;
    if (changed) {
        cs_gtk_sync_view(ctx, TRUE, FALSE);
        if (copied_new) {
            int64_t newest = cs_core_get_latest_clip_id(&ctx->core);
            if (newest >= 0 && newest != old_latest)
                cs_gtk_focus_clip_id(ctx, newest);
        }
    }
    gtk_widget_grab_focus(ctx->search_active
                          ? GTK_WIDGET(ctx->search_entry)
                          : GTK_WIDGET(ctx->list_view));
}

void cs_gtk_show_multi_dialog(CsGtkApp *ctx, int64_t clip_id,
                              char **items, int count, int is_url_list) {
    if (!ctx || !ctx->window || !items || count <= 0 || ctx->modal_open) {
        cs_ops_free_string_list(items, count);
        return;
    }

    CsMultiDialogState *ms = g_new0(CsMultiDialogState, 1);
    ms->ctx              = ctx;
    ms->clip_id          = clip_id;
    ms->is_url_list      = is_url_list;
    ms->clip_was_active  = (clip_id >= 0 && clip_id == ctx->core.active_clip_id);
    ms->dialog_clip_type = cs_core_get_type(&ctx->core, clip_id);
    ms->dialog_mime_type = cs_core_get_mime_type_alloc(&ctx->core, clip_id);
    ms->items            = items;
    ms->total_count      = count;
    ms->view_matches     = g_new0(CsListMatch, count);
    ms->expiry_orig_idx  = -1;

    const char *title = is_url_list ? "Multiple URL clipboard"
                                    : "Multiple file clipboard";

    AdwHeaderBar *hb = ADW_HEADER_BAR(adw_header_bar_new());
    ms->title_widget = ADW_WINDOW_TITLE(adw_window_title_new(title, ""));
    adw_header_bar_set_title_widget(hb, GTK_WIDGET(ms->title_widget));

    GtkWidget *btn_search = gtk_button_new_from_icon_name("system-search-symbolic");
    gtk_widget_set_tooltip_text(btn_search, is_url_list ? "Search URLs (/)" : "Search (/)");
    g_signal_connect(btn_search, "clicked", G_CALLBACK(on_multi_btn_search), ms);
    adw_header_bar_pack_start(hb, btn_search);

    GtkWidget *btn_help = gtk_button_new_from_icon_name("preferences-desktop-keyboard-shortcuts-symbolic");
    gtk_widget_set_tooltip_text(btn_help, "Shortcuts (Ctrl-?)");
    g_signal_connect(btn_help, "clicked", G_CALLBACK(on_multi_btn_help), ms);
    adw_header_bar_pack_end(hb, btn_help);

    /* Search bar */
    ms->search_entry = GTK_SEARCH_ENTRY(gtk_search_entry_new());
    gtk_search_entry_set_search_delay(ms->search_entry, 0);
    gtk_widget_set_hexpand(GTK_WIDGET(ms->search_entry), TRUE);
    gtk_search_entry_set_placeholder_text(
        ms->search_entry,
        is_url_list ? "url: filter URLs…" : "Search files & folders…");
    g_signal_connect(ms->search_entry, "search-changed",
                     G_CALLBACK(on_multi_search_changed), ms);

    ms->search_bar = GTK_SEARCH_BAR(gtk_search_bar_new());
    gtk_search_bar_set_child(ms->search_bar, GTK_WIDGET(ms->search_entry));
    gtk_search_bar_connect_entry(ms->search_bar, GTK_EDITABLE(ms->search_entry));
    gtk_search_bar_set_show_close_button(ms->search_bar, TRUE);
    g_signal_connect(ms->search_bar, "notify::search-mode-enabled",
                     G_CALLBACK(on_multi_search_bar_notify), ms);

    /* Virtualized MULTI ListView */
    ms->model     = cs_multi_list_model_new(ms->items, ms->total_count,
                                            ms->view_matches, 0, is_url_list);
    ms->selection = gtk_multi_selection_new(G_LIST_MODEL(g_object_ref(ms->model)));
    g_signal_connect(ms->selection, "selection-changed",
                     G_CALLBACK(on_multi_selection_changed), ms);

    GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
    g_signal_connect(factory, "setup",  G_CALLBACK(on_multi_row_setup),  ms);
    g_signal_connect(factory, "bind",   G_CALLBACK(on_multi_row_bind),   ms);
    g_signal_connect(factory, "unbind", G_CALLBACK(on_multi_row_unbind), ms);

    ms->list_view = GTK_LIST_VIEW(
        gtk_list_view_new(GTK_SELECTION_MODEL(g_object_ref(ms->selection)), factory));
    gtk_widget_add_css_class(GTK_WIDGET(ms->list_view), "cs-listview");
    gtk_list_view_set_single_click_activate(ms->list_view, FALSE);
    g_signal_connect(ms->list_view, "activate", G_CALLBACK(on_multi_activate), ms);

    GtkWidget *scrolled = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scrolled),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scrolled),
                                  GTK_WIDGET(ms->list_view));

    /* Footer */
    GtkWidget *footer_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(footer_box, "cs-footer");

    ms->footer_detail = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(ms->footer_detail), "cs-footer-detail");
    gtk_widget_set_hexpand(GTK_WIDGET(ms->footer_detail), TRUE);
    gtk_label_set_xalign(ms->footer_detail, 0.0f);
    gtk_label_set_ellipsize(ms->footer_detail, PANGO_ELLIPSIZE_END);

    ms->footer_right = GTK_LABEL(gtk_label_new(""));
    gtk_widget_add_css_class(GTK_WIDGET(ms->footer_right), "cs-footer-right");
    gtk_label_set_xalign(ms->footer_right, 1.0f);

    gtk_box_append(GTK_BOX(footer_box), GTK_WIDGET(ms->footer_detail));
    gtk_box_append(GTK_BOX(footer_box), GTK_WIDGET(ms->footer_right));

    AdwToolbarView *tv = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    adw_toolbar_view_add_top_bar(tv, GTK_WIDGET(hb));
    adw_toolbar_view_add_top_bar(tv, GTK_WIDGET(ms->search_bar));
    adw_toolbar_view_set_content(tv, scrolled);
    adw_toolbar_view_add_bottom_bar(tv, footer_box);

    ms->toast_overlay = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
    adw_toast_overlay_set_child(ms->toast_overlay, GTK_WIDGET(tv));

    ms->dlg = adw_dialog_new();
    adw_dialog_set_title(ms->dlg, title);
    adw_dialog_set_content_width(ms->dlg, 820);
    adw_dialog_set_content_height(ms->dlg, 520);
    adw_dialog_set_child(ms->dlg, GTK_WIDGET(ms->toast_overlay));

    GtkEventController *kctrl = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(kctrl, GTK_PHASE_CAPTURE);
    g_signal_connect(kctrl, "key-pressed", G_CALLBACK(on_multi_key_pressed), ms);
    gtk_widget_add_controller(GTK_WIDGET(ms->dlg), kctrl);

    multi_rebuild_view(ms, TRUE);

    if (!is_url_list) {
        int valid = cs_ops_multi_paths_count_valid(ms->items, ms->total_count);
        int miss  = cs_ops_multi_paths_count_missing(ms->items, ms->total_count);
        if (miss > 0 && valid > 0)
            multi_show_toast(ms, "This MULTI item has missing items.");
        else if (miss > 0 && valid == 0)
            multi_show_toast(ms, "Cannot copy: all items no longer exist.");
    } else {
        ms->expiry_timer_id = g_timeout_add(200, on_multi_expiry_tick, ms);
    }

    ctx->modal_open = TRUE;
    g_signal_connect(ms->dlg, "closed", G_CALLBACK(on_multi_dialog_closed), ms);
    adw_dialog_present(ms->dlg, GTK_WIDGET(ctx->window));
    gtk_widget_grab_focus(GTK_WIDGET(ms->list_view));
}
