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
 * clipstar-gtk-thumbs.c
 *
 * Asynchronous, thread-safe LRU thumbnail cache for clipboard rows:
 *   - CS_TYPE_IMAGE blobs stored in SQLite
 *   - CS_TYPE_FILE / CS_TYPE_MULTI local files (main list & MULTI dialog)
 *
 * Local file thumbnailing uses a 3-tier pipeline on GTask worker threads so
 * the GTK4 main thread never blocks during scrolling:
 *   1. FreeDesktop thumbnail cache (~/.cache/thumbnails via GIO)
 *   2. Fast in-process image decoding via GdkPixbuf (with EXIF orientation)
 *   3. System FreeDesktop .thumbnailer registry (videos, PDFs, Office docs,
 *      EPUBs, fonts, audio covers, AVIF/HEIF/JXL/SVG, etc.) with bounded
 *      subprocess concurrency, cancellation, and a hard timeout.
 */

#include "clipstar-gtk-internal.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CS_THUMB_DECODE_W      (CS_GTK_THUMB_W * 2)
#define CS_THUMB_DECODE_H      (CS_GTK_THUMB_H * 2)
#define CS_THUMB_EXT_SIZE      128
#define CS_THUMB_MAX_SUBPROCS  3
#define CS_THUMB_TIMEOUT_SEC   4
#define CS_THUMB_MULTI_SCAN    3

typedef struct CsThumbEntry {
    char                *key;
    GdkTexture          *texture; /* NULL means negative cache (no thumbnail) */
    struct CsThumbEntry *prev;
    struct CsThumbEntry *next;
} CsThumbEntry;

struct CsThumbCache {
    char          db_path[1024];
    GHashTable   *map;      /* key: char* (owned by CsThumbEntry) -> CsThumbEntry* */
    CsThumbEntry *lru_head; /* most recently used */
    CsThumbEntry *lru_tail; /* least recently used */
    int           size;
};

/* =========================================================================
 * LRU Cache Implementation (Main-Thread Access Only)
 * ========================================================================= */

static void lru_detach(CsThumbCache *cache, CsThumbEntry *e) {
    if (e->prev) e->prev->next = e->next;
    else         cache->lru_head = e->next;
    if (e->next) e->next->prev = e->prev;
    else         cache->lru_tail = e->prev;
    e->prev = NULL;
    e->next = NULL;
}

static void lru_push_front(CsThumbCache *cache, CsThumbEntry *e) {
    e->prev = NULL;
    e->next = cache->lru_head;
    if (cache->lru_head) cache->lru_head->prev = e;
    else                 cache->lru_tail = e;
    cache->lru_head = e;
}

static void thumb_entry_free(CsThumbEntry *e) {
    if (!e) return;
    if (e->texture) g_object_unref(e->texture);
    g_free(e->key);
    g_free(e);
}

static void make_clip_key(char *buf, size_t sz,
                          int64_t clip_id, int clip_type, int64_t timestamp) {
    char prefix = (clip_type == CS_TYPE_IMAGE) ? 'B' : 'C';
    snprintf(buf, sz, "%c:%" PRId64 ":%" PRId64, prefix, clip_id, timestamp);
}

static char *make_file_key_alloc(const char *path) {
    return g_strconcat("F:", path ? path : "", NULL);
}

CsThumbCache *cs_thumb_cache_new(const char *db_path) {
    CsThumbCache *cache = g_new0(CsThumbCache, 1);
    if (db_path)
        snprintf(cache->db_path, sizeof(cache->db_path), "%s", db_path);
    cache->map = g_hash_table_new(g_str_hash, g_str_equal);
    return cache;
}

void cs_thumb_cache_free(CsThumbCache *cache) {
    if (!cache) return;
    CsThumbEntry *cur = cache->lru_head;
    while (cur) {
        CsThumbEntry *next = cur->next;
        thumb_entry_free(cur);
        cur = next;
    }
    g_hash_table_destroy(cache->map);
    g_free(cache);
}

static gboolean thumb_cache_lookup_key(CsThumbCache *cache, const char *key,
                                       GdkTexture **out_texture) {
    if (out_texture) *out_texture = NULL;
    if (!cache || !key || !key[0]) return FALSE;

    CsThumbEntry *e = g_hash_table_lookup(cache->map, key);
    if (!e) return FALSE;

    if (e != cache->lru_head) {
        lru_detach(cache, e);
        lru_push_front(cache, e);
    }
    if (out_texture) *out_texture = e->texture;
    return TRUE;
}

static void thumb_cache_insert_key(CsThumbCache *cache, const char *key,
                                   GdkTexture *texture) {
    if (!cache || !key || !key[0]) return;

    CsThumbEntry *existing = g_hash_table_lookup(cache->map, key);
    if (existing) {
        if (existing->texture) g_object_unref(existing->texture);
        existing->texture = texture ? g_object_ref(texture) : NULL;
        if (existing != cache->lru_head) {
            lru_detach(cache, existing);
            lru_push_front(cache, existing);
        }
        return;
    }

    while (cache->size >= CS_GTK_THUMB_CAP && cache->lru_tail) {
        CsThumbEntry *victim = cache->lru_tail;
        lru_detach(cache, victim);
        g_hash_table_remove(cache->map, victim->key);
        thumb_entry_free(victim);
        cache->size--;
    }

    CsThumbEntry *e = g_new0(CsThumbEntry, 1);
    e->key     = g_strdup(key);
    e->texture = texture ? g_object_ref(texture) : NULL;

    g_hash_table_insert(cache->map, e->key, e);
    lru_push_front(cache, e);
    cache->size++;
}

gboolean cs_thumb_cache_lookup_clip(CsThumbCache *cache,
                                    int64_t clip_id,
                                    int clip_type,
                                    int64_t timestamp,
                                    GdkTexture **out_texture) {
    if (out_texture) *out_texture = NULL;
    if (!cache || clip_id < 0) return FALSE;
    char key[96];
    make_clip_key(key, sizeof(key), clip_id, clip_type, timestamp);
    return thumb_cache_lookup_key(cache, key, out_texture);
}

gboolean cs_thumb_cache_lookup_file(CsThumbCache *cache,
                                    const char *path,
                                    GdkTexture **out_texture) {
    if (out_texture) *out_texture = NULL;
    if (!cache || !path || !path[0]) return FALSE;
    char *key = make_file_key_alloc(path);
    gboolean hit = thumb_cache_lookup_key(cache, key, out_texture);
    g_free(key);
    return hit;
}

/* =========================================================================
 * GdkPixbuf -> GdkTexture Decoding Helpers
 * ========================================================================= */

static GdkTexture *pixbuf_to_texture(GdkPixbuf *pb) {
    if (!pb) return NULL;

    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    GdkPixbuf *src = oriented ? oriented : g_object_ref(pb);

    GdkPixbuf *rgba = gdk_pixbuf_get_has_alpha(src)
        ? g_object_ref(src)
        : gdk_pixbuf_add_alpha(src, FALSE, 0, 0, 0);
    g_object_unref(src);

    GdkTexture *texture = NULL;
    if (rgba) {
        int w      = gdk_pixbuf_get_width(rgba);
        int h      = gdk_pixbuf_get_height(rgba);
        int stride = gdk_pixbuf_get_rowstride(rgba);
        const guchar *pixels = gdk_pixbuf_get_pixels(rgba);
        if (w > 0 && h > 0 && stride > 0 && pixels) {
            GBytes *bytes = g_bytes_new(pixels, (gsize)h * (gsize)stride);
            texture = gdk_memory_texture_new(w, h, GDK_MEMORY_R8G8B8A8,
                                             bytes, (gsize)stride);
            g_bytes_unref(bytes);
        }
        g_object_unref(rgba);
    }
    return texture;
}

static void on_pixbuf_size_prepared(GdkPixbufLoader *loader,
                                    int width, int height,
                                    gpointer userdata) {
    (void)userdata;
    if (width <= 0 || height <= 0) return;

    double sx = (double)CS_THUMB_DECODE_W / (double)width;
    double sy = (double)CS_THUMB_DECODE_H / (double)height;
    double scale = sx < sy ? sx : sy;
    if (scale >= 1.0) return;

    int tw = (int)(width * scale + 0.5);
    int th = (int)(height * scale + 0.5);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    gdk_pixbuf_loader_set_size(loader, tw, th);
}

static GdkTexture *decode_blob_to_texture(const unsigned char *data, size_t len) {
    if (!data || len == 0) return NULL;

    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    g_signal_connect(loader, "size-prepared",
                     G_CALLBACK(on_pixbuf_size_prepared), NULL);

    GError *err = NULL;
    gboolean ok = gdk_pixbuf_loader_write(loader, data, len, &err);
    g_clear_error(&err);

    gboolean closed = gdk_pixbuf_loader_close(loader, &err);
    g_clear_error(&err);

    GdkPixbuf *pb = (ok && closed) ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
    GdkTexture *texture = pixbuf_to_texture(pb);

    g_object_unref(loader);
    return texture;
}

static GdkTexture *decode_file_to_texture(const char *path) {
    if (!path || !path[0]) return NULL;

    GError *err = NULL;
    GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(
        path, CS_THUMB_DECODE_W, CS_THUMB_DECODE_H, TRUE, &err);
    g_clear_error(&err);
    if (!pb) return NULL;

    GdkTexture *tex = pixbuf_to_texture(pb);
    g_object_unref(pb);
    return tex;
}

/* =========================================================================
 * FreeDesktop .thumbnailer Registry & Sandboxed Subprocess Runner
 * ========================================================================= */

static GHashTable *g_thumbnailer_map = NULL; /* mime -> GPtrArray* of char* exec */
static GOnce       g_thumbnailer_once = G_ONCE_INIT;

static GMutex g_subproc_mutex;
static GCond  g_subproc_cond;
static int    g_subproc_active = 0;

static gboolean program_is_available(const char *prog) {
    if (!prog || !prog[0]) return FALSE;
    if (g_path_is_absolute(prog))
        return g_file_test(prog, G_FILE_TEST_IS_EXECUTABLE);
    char *found = g_find_program_in_path(prog);
    if (!found) return FALSE;
    g_free(found);
    return TRUE;
}

static void ptr_array_free_strings(gpointer data) {
    GPtrArray *arr = data;
    if (arr) g_ptr_array_free(arr, TRUE);
}

static void register_thumbnailer_file(GHashTable *map, const char *filepath) {
    GKeyFile *kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, filepath, G_KEY_FILE_NONE, NULL)) {
        g_key_file_unref(kf);
        return;
    }

    char *try_exec = g_key_file_get_string(kf, "Thumbnailer Entry", "TryExec", NULL);
    char *exec_cmd = g_key_file_get_string(kf, "Thumbnailer Entry", "Exec", NULL);
    gsize mime_n = 0;
    char **mimes = g_key_file_get_string_list(kf, "Thumbnailer Entry", "MimeType",
                                              &mime_n, NULL);
    g_key_file_unref(kf);

    if (!exec_cmd || !exec_cmd[0] || !mimes || mime_n == 0) {
        g_free(try_exec);
        g_free(exec_cmd);
        g_strfreev(mimes);
        return;
    }

    gboolean available = FALSE;
    if (try_exec && try_exec[0]) {
        available = program_is_available(try_exec);
    } else {
        int argc = 0;
        char **argv = NULL;
        if (g_shell_parse_argv(exec_cmd, &argc, &argv, NULL) && argc > 0 && argv[0]) {
            available = program_is_available(argv[0]);
        }
        g_strfreev(argv);
    }

    if (available) {
        for (gsize i = 0; i < mime_n; i++) {
            if (!mimes[i] || !mimes[i][0]) continue;
            GPtrArray *list = g_hash_table_lookup(map, mimes[i]);
            if (!list) {
                list = g_ptr_array_new_with_free_func(g_free);
                g_hash_table_insert(map, g_strdup(mimes[i]), list);
            }
            /* Avoid duplicate Exec entries for the same MIME type */
            gboolean dup = FALSE;
            for (guint j = 0; j < list->len; j++) {
                if (strcmp(g_ptr_array_index(list, j), exec_cmd) == 0) {
                    dup = TRUE;
                    break;
                }
            }
            if (!dup)
                g_ptr_array_add(list, g_strdup(exec_cmd));
        }
    }

    g_free(try_exec);
    g_free(exec_cmd);
    g_strfreev(mimes);
}

static void scan_thumbnailers_dir(GHashTable *map, const char *dir_path) {
    GDir *dir = g_dir_open(dir_path, 0, NULL);
    if (!dir) return;

    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    const char *name;
    while ((name = g_dir_read_name(dir)) != NULL) {
        if (g_str_has_suffix(name, ".thumbnailer"))
            g_ptr_array_add(names, g_strdup(name));
    }
    g_dir_close(dir);

    /* Deterministic order */
    if (names->len > 1) {
        for (guint i = 0; i + 1 < names->len; i++) {
            for (guint j = i + 1; j < names->len; j++) {
                const char *a = g_ptr_array_index(names, i);
                const char *b = g_ptr_array_index(names, j);
                if (strcmp(a, b) > 0) {
                    g_ptr_array_index(names, i) = (gpointer)b;
                    g_ptr_array_index(names, j) = (gpointer)a;
                }
            }
        }
    }

    for (guint i = 0; i < names->len; i++) {
        char *full = g_build_filename(dir_path, g_ptr_array_index(names, i), NULL);
        register_thumbnailer_file(map, full);
        g_free(full);
    }

    g_ptr_array_free(names, TRUE);
}

static gpointer init_thumbnailer_registry(gpointer data) {
    (void)data;
    GHashTable *map = g_hash_table_new_full(
        g_str_hash, g_str_equal, g_free, ptr_array_free_strings);

    const char *user_data = g_get_user_data_dir();
    if (user_data && user_data[0]) {
        char *udir = g_build_filename(user_data, "thumbnailers", NULL);
        scan_thumbnailers_dir(map, udir);
        g_free(udir);
    }

    const char *const *sys_dirs = g_get_system_data_dirs();
    if (sys_dirs) {
        for (int i = 0; sys_dirs[i]; i++) {
            char *sdir = g_build_filename(sys_dirs[i], "thumbnailers", NULL);
            scan_thumbnailers_dir(map, sdir);
            g_free(sdir);
        }
    }

    g_thumbnailer_map = map;
    return map;
}

static GPtrArray *lookup_thumbnailers_for_mime(const char *mime) {
    if (!mime || !mime[0]) return NULL;
    g_once(&g_thumbnailer_once, init_thumbnailer_registry, NULL);
    if (!g_thumbnailer_map) return NULL;
    return g_hash_table_lookup(g_thumbnailer_map, mime);
}

static char *expand_thumbnailer_token(const char *tok,
                                      const char *input_path,
                                      const char *input_uri,
                                      const char *output_path,
                                      const char *size_str) {
    GString *out = g_string_new(NULL);
    for (const char *p = tok; *p; p++) {
        if (*p == '%' && p[1]) {
            p++;
            switch (*p) {
                case 'i': g_string_append(out, input_path  ? input_path  : ""); break;
                case 'u': g_string_append(out, input_uri   ? input_uri   : ""); break;
                case 'o': g_string_append(out, output_path ? output_path : ""); break;
                case 's': g_string_append(out, size_str    ? size_str    : "128"); break;
                case '%': g_string_append_c(out, '%'); break;
                default:
                    g_string_append_c(out, '%');
                    g_string_append_c(out, *p);
                    break;
            }
        } else {
            g_string_append_c(out, *p);
        }
    }
    return g_string_free(out, FALSE);
}

static void on_parent_cancellable_cancelled(GCancellable *parent, gpointer userdata) {
    (void)parent;
    GCancellable *sub = userdata;
    if (sub) g_cancellable_cancel(sub);
}

static gboolean on_subproc_timeout(gpointer userdata) {
    GCancellable *sub = userdata;
    if (sub) g_cancellable_cancel(sub);
    return G_SOURCE_REMOVE;
}

static GdkTexture *run_thumbnailer_exec(const char *exec_tmpl,
                                        const char *input_path,
                                        const char *input_uri,
                                        GCancellable *cancellable) {
    if (!exec_tmpl || !exec_tmpl[0] || !input_path || !input_uri)
        return NULL;
    if (cancellable && g_cancellable_is_cancelled(cancellable))
        return NULL;

    int argc = 0;
    char **raw_argv = NULL;
    if (!g_shell_parse_argv(exec_tmpl, &argc, &raw_argv, NULL) || argc <= 0) {
        g_strfreev(raw_argv);
        return NULL;
    }

    char *tmp_path = NULL;
    int tmp_fd = g_file_open_tmp("clipstar-thumb-XXXXXX.png", &tmp_path, NULL);
    if (tmp_fd < 0 || !tmp_path) {
        g_strfreev(raw_argv);
        g_free(tmp_path);
        return NULL;
    }
    g_close(tmp_fd, NULL);

    char size_str[16];
    snprintf(size_str, sizeof(size_str), "%d", CS_THUMB_EXT_SIZE);

    char **argv = g_new0(char *, (gsize)argc + 1);
    for (int i = 0; i < argc; i++) {
        argv[i] = expand_thumbnailer_token(raw_argv[i], input_path, input_uri,
                                           tmp_path, size_str);
    }
    g_strfreev(raw_argv);

    /* Limit concurrent external thumbnailers without blocking cancellation */
    g_mutex_lock(&g_subproc_mutex);
    while (g_subproc_active >= CS_THUMB_MAX_SUBPROCS &&
           !(cancellable && g_cancellable_is_cancelled(cancellable))) {
        gint64 deadline = g_get_monotonic_time() + 50 * G_TIME_SPAN_MILLISECOND;
        g_cond_wait_until(&g_subproc_cond, &g_subproc_mutex, deadline);
    }
    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
        g_mutex_unlock(&g_subproc_mutex);
        g_strfreev(argv);
        g_unlink(tmp_path);
        g_free(tmp_path);
        return NULL;
    }
    g_subproc_active++;
    g_mutex_unlock(&g_subproc_mutex);

    GdkTexture *tex = NULL;
    GSubprocess *proc = g_subprocess_newv(
        (const char *const *)argv,
        G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
        NULL);

    if (proc) {
        GCancellable *sub_cancel = g_cancellable_new();
        gulong cancel_id = 0;
        if (cancellable) {
            cancel_id = g_cancellable_connect(
                cancellable,
                G_CALLBACK(on_parent_cancellable_cancelled),
                g_object_ref(sub_cancel),
                g_object_unref);
        }

        GSource *timeout_src = g_timeout_source_new_seconds(CS_THUMB_TIMEOUT_SEC);
        g_source_set_callback(timeout_src, on_subproc_timeout,
                              g_object_ref(sub_cancel), g_object_unref);
        g_source_attach(timeout_src, NULL);

        gboolean waited = g_subprocess_wait(proc, sub_cancel, NULL);
        if (!waited || g_cancellable_is_cancelled(sub_cancel)) {
            g_subprocess_force_exit(proc);
            g_subprocess_wait(proc, NULL, NULL);
        }

        g_source_destroy(timeout_src);
        g_source_unref(timeout_src);
        if (cancellable && cancel_id)
            g_cancellable_disconnect(cancellable, cancel_id);

        if (waited && !g_cancellable_is_cancelled(sub_cancel) &&
            g_subprocess_get_successful(proc)) {
            struct stat st;
            if (stat(tmp_path, &st) == 0 && st.st_size > 0)
                tex = decode_file_to_texture(tmp_path);
        }

        g_object_unref(sub_cancel);
        g_object_unref(proc);
    }

    g_mutex_lock(&g_subproc_mutex);
    g_subproc_active--;
    g_cond_signal(&g_subproc_cond);
    g_mutex_unlock(&g_subproc_mutex);

    g_strfreev(argv);
    g_unlink(tmp_path);
    g_free(tmp_path);
    return tex;
}

static GdkTexture *generate_thumbnail_for_local_file(const char *path,
                                                     GCancellable *cancellable) {
    if (!path || !path[0]) return NULL;
    if (cancellable && g_cancellable_is_cancelled(cancellable)) return NULL;

    GFile *file = g_file_new_for_path(path);
    if (!file) return NULL;

    GFileInfo *info = g_file_query_info(
        file,
        G_FILE_ATTRIBUTE_STANDARD_TYPE ","
        G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE ","
        G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE ","
        G_FILE_ATTRIBUTE_THUMBNAIL_PATH ","
        G_FILE_ATTRIBUTE_THUMBNAIL_IS_VALID,
        G_FILE_QUERY_INFO_NONE,
        cancellable,
        NULL);

    if (!info) {
        g_object_unref(file);
        return NULL;
    }

    /* Only thumbnail regular files (skip directories, pipes, missing files) */
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
        g_object_unref(info);
        g_object_unref(file);
        return NULL;
    }

    GdkTexture *tex = NULL;

    /* Tier 1: FreeDesktop thumbnail cache (~/.cache/thumbnails) */
    const char *cached_thumb = g_file_info_get_attribute_byte_string(
        info, G_FILE_ATTRIBUTE_THUMBNAIL_PATH);
    gboolean cached_valid = g_file_info_get_attribute_boolean(
        info, G_FILE_ATTRIBUTE_THUMBNAIL_IS_VALID);
    if (cached_thumb && cached_thumb[0] && cached_valid) {
        tex = decode_file_to_texture(cached_thumb);
        if (tex) {
            g_object_unref(info);
            g_object_unref(file);
            return tex;
        }
    }

    const char *ct = g_file_info_get_content_type(info);
    if (!ct || !ct[0]) {
        ct = g_file_info_get_attribute_string(
            info, G_FILE_ATTRIBUTE_STANDARD_FAST_CONTENT_TYPE);
    }
    char *mime = (ct && ct[0]) ? g_content_type_get_mime_type(ct) : NULL;

    /* Tier 2: Fast in-process image decode for image MIME types */
    if (mime && g_str_has_prefix(mime, "image/") &&
        !(cancellable && g_cancellable_is_cancelled(cancellable))) {
        tex = decode_file_to_texture(path);
        if (tex) {
            g_free(mime);
            g_object_unref(info);
            g_object_unref(file);
            return tex;
        }
    }

    /* Tier 3: System FreeDesktop .thumbnailer registry */
    if (mime && !(cancellable && g_cancellable_is_cancelled(cancellable))) {
        GPtrArray *execs = lookup_thumbnailers_for_mime(mime);
        if (execs && execs->len > 0) {
            char *uri = g_file_get_uri(file);
            if (uri) {
                for (guint i = 0; i < execs->len; i++) {
                    if (cancellable && g_cancellable_is_cancelled(cancellable))
                        break;
                    const char *tmpl = g_ptr_array_index(execs, i);
                    tex = run_thumbnailer_exec(tmpl, path, uri, cancellable);
                    if (tex) break;
                }
                g_free(uri);
            }
        }
    }

    g_free(mime);
    g_object_unref(info);
    g_object_unref(file);
    return tex;
}

/* =========================================================================
 * Async Task Dispatch (Clip & Direct File Modes)
 * ========================================================================= */

typedef enum {
    CS_THUMB_REQ_CLIP = 0,
    CS_THUMB_REQ_FILE
} CsThumbReqKind;

typedef struct {
    CsThumbCache       *cache;
    CsThumbReqKind      kind;
    char                db_path[1024];
    int64_t             clip_id;
    int                 clip_type;
    int64_t             timestamp;
    char               *file_path;      /* input path (REQ_FILE) or resolved path (REQ_CLIP) */
    CsThumbCallback     clip_callback;
    CsFileThumbCallback file_callback;
    gpointer            userdata;
} CsThumbTaskData;

static void thumb_task_data_free(gpointer data) {
    CsThumbTaskData *td = data;
    if (!td) return;
    g_free(td->file_path);
    g_free(td);
}

static GdkTexture *load_clip_thumb_in_worker(CsThumbTaskData *td,
                                             GCancellable *cancellable) {
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(td->db_path, &db,
                        SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX,
                        NULL) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return NULL;
    }
    sqlite3_busy_timeout(db, 300);

    GdkTexture *tex = NULL;

    if (td->clip_type == CS_TYPE_IMAGE) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, "SELECT blob FROM clips WHERE id = ?;",
                               -1, &stmt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(stmt, 1, td->clip_id);
            if (sqlite3_step(stmt) == SQLITE_ROW &&
                !(cancellable && g_cancellable_is_cancelled(cancellable))) {
                const unsigned char *blob = sqlite3_column_blob(stmt, 0);
                int nbytes = sqlite3_column_bytes(stmt, 0);
                if (blob && nbytes > 0)
                    tex = decode_blob_to_texture(blob, (size_t)nbytes);
            }
            sqlite3_finalize(stmt);
        }
        sqlite3_close(db);
        return tex;
    }

    /* CS_TYPE_FILE or CS_TYPE_MULTI (file list): fetch text payload and close DB promptly */
    char *raw_text = NULL;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT COALESCE(text, '') FROM clips WHERE id = ?;",
                           -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, td->clip_id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *t = (const char *)sqlite3_column_text(stmt, 0);
            if (t && t[0]) raw_text = g_strdup(t);
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);

    if (!raw_text || (cancellable && g_cancellable_is_cancelled(cancellable))) {
        g_free(raw_text);
        return NULL;
    }

    int count = 0;
    char **paths = cs_ops_file_paths_from_payload_alloc(raw_text, &count);
    g_free(raw_text);

    if (!paths || count <= 0) {
        cs_ops_free_string_list(paths, count);
        return NULL;
    }

    int tried_regular = 0;
    int max_try = (td->clip_type == CS_TYPE_MULTI) ? CS_THUMB_MULTI_SCAN : 1;
    for (int i = 0; i < count && tried_regular < max_try; i++) {
        if (cancellable && g_cancellable_is_cancelled(cancellable))
            break;
        if (!paths[i] || !paths[i][0]) continue;

        struct stat st;
        if (stat(paths[i], &st) != 0 || !S_ISREG(st.st_mode))
            continue;

        tried_regular++;
        tex = generate_thumbnail_for_local_file(paths[i], cancellable);
        if (tex) {
            if (td->clip_type == CS_TYPE_FILE)
                td->file_path = g_strdup(paths[i]);
            break;
        }
    }

    cs_ops_free_string_list(paths, count);
    return tex;
}

static void thumb_worker_thread(GTask *task, gpointer source_obj,
                                gpointer task_data, GCancellable *cancellable) {
    (void)source_obj;
    CsThumbTaskData *td = task_data;

    if (cancellable && g_cancellable_is_cancelled(cancellable)) {
        g_task_return_pointer(task, NULL, NULL);
        return;
    }

    GdkTexture *tex = NULL;
    if (td->kind == CS_THUMB_REQ_CLIP) {
        tex = load_clip_thumb_in_worker(td, cancellable);
    } else if (td->file_path && td->file_path[0]) {
        tex = generate_thumbnail_for_local_file(td->file_path, cancellable);
    }

    g_task_return_pointer(task, tex, g_object_unref);
}

static void on_thumb_task_done(GObject *source, GAsyncResult *res, gpointer userdata) {
    (void)source;
    CsThumbTaskData *td = userdata;
    GTask *task = G_TASK(res);

    GdkTexture *tex = g_task_propagate_pointer(task, NULL);
    GCancellable *cancellable = g_task_get_cancellable(task);
    gboolean cancelled = cancellable && g_cancellable_is_cancelled(cancellable);

    if (!cancelled && td->cache) {
        if (td->kind == CS_THUMB_REQ_CLIP) {
            char key[96];
            make_clip_key(key, sizeof(key), td->clip_id, td->clip_type, td->timestamp);
            thumb_cache_insert_key(td->cache, key, tex);

            if (tex && td->file_path && td->file_path[0]) {
                char *fkey = make_file_key_alloc(td->file_path);
                thumb_cache_insert_key(td->cache, fkey, tex);
                g_free(fkey);
            }

            if (td->clip_callback)
                td->clip_callback(td->clip_id, td->timestamp, tex, td->userdata);
        } else {
            char *fkey = make_file_key_alloc(td->file_path);
            thumb_cache_insert_key(td->cache, fkey, tex);
            g_free(fkey);

            if (td->file_callback)
                td->file_callback(td->file_path, tex, td->userdata);
        }
    }

    if (tex) g_object_unref(tex);
}

void cs_thumb_cache_load_clip_async(CsThumbCache *cache,
                                    int64_t clip_id,
                                    int clip_type,
                                    int64_t timestamp,
                                    GCancellable *cancellable,
                                    CsThumbCallback callback,
                                    gpointer userdata) {
    if (!cache || clip_id < 0 || !cache->db_path[0]) return;

    GdkTexture *cached = NULL;
    if (cs_thumb_cache_lookup_clip(cache, clip_id, clip_type, timestamp, &cached)) {
        if (callback) callback(clip_id, timestamp, cached, userdata);
        return;
    }

    CsThumbTaskData *td = g_new0(CsThumbTaskData, 1);
    td->cache         = cache;
    td->kind          = CS_THUMB_REQ_CLIP;
    snprintf(td->db_path, sizeof(td->db_path), "%s", cache->db_path);
    td->clip_id       = clip_id;
    td->clip_type     = clip_type;
    td->timestamp     = timestamp;
    td->clip_callback = callback;
    td->userdata      = userdata;

    GTask *task = g_task_new(NULL, cancellable, on_thumb_task_done, td);
    g_task_set_task_data(task, td, thumb_task_data_free);
    g_task_run_in_thread(task, thumb_worker_thread);
    g_object_unref(task);
}

void cs_thumb_cache_load_file_async(CsThumbCache *cache,
                                    const char *path,
                                    GCancellable *cancellable,
                                    CsFileThumbCallback callback,
                                    gpointer userdata) {
    if (!cache || !path || !path[0]) return;

    GdkTexture *cached = NULL;
    if (cs_thumb_cache_lookup_file(cache, path, &cached)) {
        if (callback) callback(path, cached, userdata);
        return;
    }

    CsThumbTaskData *td = g_new0(CsThumbTaskData, 1);
    td->cache         = cache;
    td->kind          = CS_THUMB_REQ_FILE;
    td->file_path     = g_strdup(path);
    td->file_callback = callback;
    td->userdata      = userdata;

    GTask *task = g_task_new(NULL, cancellable, on_thumb_task_done, td);
    g_task_set_task_data(task, td, thumb_task_data_free);
    g_task_run_in_thread(task, thumb_worker_thread);
    g_object_unref(task);
}
