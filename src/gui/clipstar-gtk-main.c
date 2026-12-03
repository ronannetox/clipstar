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
 * clipstar-gtk-main.c
 *
 * Entry point, embedded CSS styling, and AdwApplication resident/standalone
 * lifecycle for the GTK4 / libadwaita frontend (clipstar-gtk).
 */

#include "clipstar-gtk-internal.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *CS_GTK_CSS =
    ".cs-listview { background: transparent; }\n"
    ".cs-listview > row { padding: 4px 10px; transition: none; }\n"
    ".cs-row { min-height: 32px; font-family: Monospace; font-size: 12pt; }\n"
    ".cs-dot { font-family: Monospace; font-size: 12pt; font-weight: 700; min-width: 16px; }\n"
    ".cs-dot-active { color: #e01b24; }\n"
    ".cs-num { font-family: Monospace; font-size: 12pt; opacity: 0.65; }\n"
    ".cs-pin-mark { color: @accent_color; opacity: 1.0; font-weight: 700; }\n"
    ".cs-btn-unpin { color: @accent_color; background: alpha(@accent_bg_color, 0.16); }\n"
    ".cs-badge {\n"
    "  font-family: Monospace;\n"
    "  font-size: 12pt;\n"
    "  font-weight: 700;\n"
    "  padding: 2px 8px;\n"
    "  border-radius: 5px;\n"
    "  min-width: 78px;\n"
    "}\n"
    ".cs-badge-text    { background: alpha(#2ec27e, 0.22); color: #26a269; }\n"
    ".cs-badge-image   { background: alpha(#c061cb, 0.24); color: #9141ac; }\n"
    ".cs-badge-file    { background: alpha(#e5a50a, 0.24); color: #b5835a; }\n"
    ".cs-badge-folder  { background: alpha(#3584e4, 0.24); color: #1c71d8; }\n"
    ".cs-badge-url     { background: alpha(#00b4d8, 0.22); color: #0096c7; }\n"
    ".cs-badge-multi   { background: #9141ac; color: #ffffff; }\n"
    ".cs-badge-missing { background: #e01b24; color: #ffffff; }\n"
    ".cs-time { font-family: Monospace; font-size: 12pt; opacity: 0.65; }\n"
    ".cs-preview { font-family: Monospace; font-size: 12pt; }\n"
    ".cs-thumb { border-radius: 4px; background: alpha(currentColor, 0.08); }\n"
    "searchbar text { font-family: Monospace; font-size: 12pt; }\n"
    "textview.monospace { font-family: Monospace; font-size: 12pt; }\n"
    ".cs-footer {\n"
    "  padding: 7px 12px;\n"
    "  border-top: 1px solid alpha(currentColor, 0.12);\n"
    "  background: alpha(currentColor, 0.03);\n"
    "}\n"
    ".cs-footer-detail { font-family: Monospace; font-size: 12pt; opacity: 0.78; }\n"
    ".cs-footer-right  { font-family: Monospace; font-size: 12pt; font-weight: 600; }\n"
    ".cs-footer-sel    { color: #26a269; }\n"
    ".cs-footer-expiry { color: #e5a50a; }\n"
    ".cs-keycap {\n"
    "  font-family: Monospace;\n"
    "  font-size: 12pt;\n"
    "  font-weight: 600;\n"
    "  padding: 3px 8px;\n"
    "  border-radius: 6px;\n"
    "  background: alpha(currentColor, 0.10);\n"
    "  border: 1px solid alpha(currentColor, 0.14);\n"
    "}\n";

static void print_version(void) {
    printf("clipstar-gtk %s\n", CLIPSTAR_VERSION);
}

static void print_usage(void) {
    printf(
        "Usage: clipstar-gtk [OPTION]\n"
        "\n"
        "GTK4 / libadwaita graphical frontend for clipstar.\n"
        "\n"
        "Options:\n"
        "  --resident     Run in resident single-instance mode (default)\n"
        "  --background   Start pre-warmed resident instance hidden in background\n"
        "  --standalone   Run as a one-shot window and exit on copy or close\n"
        "  --quit         Quit a running resident clipstar-gtk instance\n"
        "  --help, -h     Show this help and exit\n"
        "  --version, -v  Show version and exit\n"
    );
}

static void install_css(void) {
    GdkDisplay *display = gdk_display_get_default();
    if (!display) return;
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, CS_GTK_CSS);
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

static void on_app_quit_action(GSimpleAction *action, GVariant *param, gpointer userdata) {
    (void)action;
    (void)param;
    CsGtkApp *ctx = userdata;
    cs_gtk_stop_polling(ctx);
    if (ctx->resident_mode) {
        ctx->resident_mode = FALSE;
        g_application_release(G_APPLICATION(ctx->app));
    }
    g_application_quit(G_APPLICATION(ctx->app));
}

static void on_app_startup(GApplication *app, gpointer userdata) {
    CsGtkApp *ctx = userdata;

    install_css();

    GSimpleAction *quit_act = g_simple_action_new("quit", NULL);
    g_signal_connect(quit_act, "activate", G_CALLBACK(on_app_quit_action), ctx);
    g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(quit_act));
    g_object_unref(quit_act);

    resolve_db_path();
    cs_core_init(&ctx->core);
    if (!cs_core_open(&ctx->core, g_db_path)) {
        fprintf(stderr, "clipstar-gtk: could not open database: %s\n"
                        "  Path: %s\n"
                        "  Is clipstar --daemon running?\n",
                ctx->core.db ? sqlite3_errmsg(ctx->core.db) : "cannot open database",
                g_db_path);
        cs_core_close(&ctx->core);
        g_application_quit(app);
        return;
    }

    cs_core_fts_setup(&ctx->core);
    cs_ipc_tracker_init(&ctx->share_tracker, &ctx->core);
    ctx->thumb_cache = cs_thumb_cache_new(g_db_path);
    ctx->detail_pending_id   = -1;
    ctx->detail_displayed_id = -1;
    ctx->expiry_focused_id   = -1;
    ctx->search_restore_id   = -1;
    ctx->first_present       = TRUE;

    cs_gtk_window_build(ctx);
    cs_gtk_sync_view(ctx, FALSE, FALSE);

    if (ctx->resident_mode) {
        /* Keep the application alive after window hides so re-activation
           reopens the pre-warmed window in ~15-30ms. */
        g_application_hold(app);
    }
}

static void on_app_activate(GApplication *app, gpointer userdata) {
    (void)app;
    CsGtkApp *ctx = userdata;
    if (!ctx->window) return;

    if (ctx->background_start) {
        /* First activation from --background stays hidden; future activations
           (e.g. global shortcut invoking clipstar-gtk) present immediately. */
        ctx->background_start = FALSE;
        gtk_widget_set_visible(GTK_WIDGET(ctx->window), FALSE);
        return;
    }

    cs_gtk_window_present_and_sync(ctx);
}

static void on_app_shutdown(GApplication *app, gpointer userdata) {
    (void)app;
    CsGtkApp *ctx = userdata;
    cs_gtk_stop_polling(ctx);
    cs_thumb_cache_free(ctx->thumb_cache);
    ctx->thumb_cache = NULL;
    g_clear_object(&ctx->model);
    g_clear_object(&ctx->selection);
    cs_core_close(&ctx->core);
}

int main(int argc, char *argv[]) {
    setlocale(LC_ALL, "");

    gboolean resident_mode    = TRUE;
    gboolean background_start = FALSE;
    gboolean want_quit        = FALSE;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage();
            return 0;
        }
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            print_version();
            return 0;
        }
        if (strcmp(argv[i], "--standalone") == 0) {
            resident_mode = FALSE;
        } else if (strcmp(argv[i], "--resident") == 0) {
            resident_mode = TRUE;
        } else if (strcmp(argv[i], "--background") == 0) {
            resident_mode    = TRUE;
            background_start = TRUE;
        } else if (strcmp(argv[i], "--quit") == 0) {
            want_quit = TRUE;
        } else {
            fprintf(stderr, "clipstar-gtk: invalid argument: %s\n", argv[i]);
            fprintf(stderr, "Try 'clipstar-gtk --help' for more information.\n");
            return 1;
        }
    }

    if (want_quit) {
        GApplication *remote = g_application_new(CS_GTK_APP_ID,
                                                 G_APPLICATION_DEFAULT_FLAGS);
        GError *err = NULL;
        if (g_application_register(remote, NULL, &err)) {
            if (g_application_get_is_remote(remote)) {
                g_action_group_activate_action(G_ACTION_GROUP(remote), "quit", NULL);
            }
        }
        g_clear_error(&err);
        g_object_unref(remote);
        return 0;
    }

    CsGtkApp ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.resident_mode    = resident_mode;
    ctx.background_start = background_start;

    GApplicationFlags flags = resident_mode
        ? G_APPLICATION_DEFAULT_FLAGS
        : G_APPLICATION_NON_UNIQUE;

    ctx.app = adw_application_new(CS_GTK_APP_ID, flags);
    g_signal_connect(ctx.app, "startup",  G_CALLBACK(on_app_startup),  &ctx);
    g_signal_connect(ctx.app, "activate", G_CALLBACK(on_app_activate), &ctx);
    g_signal_connect(ctx.app, "shutdown", G_CALLBACK(on_app_shutdown), &ctx);

    /* Pass only argv[0] so GApplication doesn't reject our custom CLI flags */
    char *gtk_argv[2] = { argv[0], NULL };
    int status = g_application_run(G_APPLICATION(ctx.app), 1, gtk_argv);
    g_object_unref(ctx.app);
    return status;
}
