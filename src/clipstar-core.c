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
 * clipstar-core.c
 *
 * UI-agnostic clipboard store, incremental SQLite cache (PRAGMA data_version),
 * fast UTF-8 fuzzy search engine, and clipboard/DB operations.
 */

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "clipstar-core.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int64_t cs_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void db_ensure_pinned_order(sqlite3 *db) {
    char *err = NULL;

    if (sqlite3_exec(db,
        "ALTER TABLE clips ADD COLUMN pinned_at INTEGER NOT NULL DEFAULT 0;",
        NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
    }

    sqlite3_stmt *stmt = NULL;
    int64_t max_pinned_at = 0;

    if (sqlite3_prepare_v2(db,
        "SELECT COALESCE(MAX(pinned_at), 0) FROM clips;",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            max_pinned_at = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }

    stmt = NULL;
    if (sqlite3_prepare_v2(db,
        "SELECT id FROM clips "
        "WHERE starred = 1 AND COALESCE(pinned_at, 0) = 0 "
        "ORDER BY timestamp DESC, id DESC;",
        -1, &stmt, NULL) != SQLITE_OK) {
        return;
    }

    sqlite3_stmt *up = NULL;
    if (sqlite3_prepare_v2(db,
        "UPDATE clips SET pinned_at = ? WHERE id = ?;",
        -1, &up, NULL) != SQLITE_OK) {
        sqlite3_finalize(stmt);
        return;
    }

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        int64_t id = sqlite3_column_int64(stmt, 0);
        max_pinned_at++;

        sqlite3_reset(up);
        sqlite3_clear_bindings(up);
        sqlite3_bind_int64(up, 1, max_pinned_at);
        sqlite3_bind_int64(up, 2, id);
        sqlite3_step(up);
    }

    sqlite3_finalize(up);
    sqlite3_finalize(stmt);
}

void cs_core_init(CsCore *core) {
    if (!core) return;
    memset(core, 0, sizeof(*core));
    core->active_clip_id = -1;
}

int cs_core_open(CsCore *core, const char *db_path) {
    if (!core || !db_path || !db_path[0]) return 0;

    int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX;
    if (sqlite3_open_v2(db_path, &core->db, flags, NULL) != SQLITE_OK) {
        return 0;
    }

    sqlite3_exec(core->db, "PRAGMA journal_mode=WAL;",   NULL, NULL, NULL);
    sqlite3_exec(core->db, "PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
    sqlite3_exec(core->db, "PRAGMA temp_store=MEMORY;",  NULL, NULL, NULL);
    sqlite3_exec(core->db, "PRAGMA cache_size=-8192;",   NULL, NULL, NULL);
    sqlite3_busy_timeout(core->db, 1000);

    db_ensure_pinned_order(core->db);
    cs_db_ensure_app_state(core->db);
    cs_db_ensure_link_metadata(core->db);
    cs_db_ensure_activation_metadata(core->db);

    core->cache_valid = 0;
    core->cache_dirty = 1;
    core->view_valid = 0;
    return 1;
}

static void cs_core_free_cached_strings(CsCore *core) {
    if (!core) return;
    for (int i = 0; i < core->all_count; i++) {
        free(core->all_clips[i].clip.preview);
        free(core->all_clips[i].clip.mime_type);
    }
    core->all_count = 0;
    core->cp_arena_len = 0;
}

void cs_core_close(CsCore *core) {
    if (!core) return;

    cs_core_free_cached_strings(core);
    free(core->all_clips);
    free(core->cp_arena);
    free(core->view);

    core->all_clips = NULL;
    core->all_cap = 0;
    core->cp_arena = NULL;
    core->cp_arena_cap = 0;
    core->view = NULL;
    core->view_count = 0;
    core->view_cap = 0;

    if (core->db) {
        sqlite3_close(core->db);
        core->db = NULL;
    }

    core->fts_ready = 0;
    core->cache_valid = 0;
    core->cache_dirty = 0;
    core->view_valid = 0;
}

static int fts_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        return 0;
    }
    return 1;
}

static int fts_is_external_content(sqlite3 *db) {
    sqlite3_stmt *stmt = NULL;
    int is_ext = 0;
    if (sqlite3_prepare_v2(db,
        "SELECT sql FROM sqlite_schema WHERE name = 'clips_fts' AND type = 'table';",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *sql = (const char *)sqlite3_column_text(stmt, 0);
            if (sql && strstr(sql, "tokenize='trigram'"))
                is_ext = 1;
        }
        sqlite3_finalize(stmt);
    }
    return is_ext;
}

static int fts_supports_multi_url(sqlite3 *db) {
    sqlite3_stmt *stmt = NULL;
    int supported = 0;

    if (sqlite3_prepare_v2(db,
        "SELECT sql FROM sqlite_schema "
        "WHERE name = 'clips_fts_view' AND type = 'view';",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *sql = (const char *)sqlite3_column_text(stmt, 0);
            if (sql && strstr(sql, CS_MIME_MULTI_URL))
                supported = 1;
        }
        sqlite3_finalize(stmt);
    }

    return supported;
}

int cs_core_fts_sync(CsCore *core) {
    if (!core || !core->db || !core->fts_ready) return 0;
    return fts_exec(core->db, "INSERT INTO clips_fts(clips_fts) VALUES ('rebuild');");
}

int cs_core_fts_setup(CsCore *core) {
    if (!core || !core->db) return 0;

    if (!fts_is_external_content(core->db) || !fts_supports_multi_url(core->db)) {
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_ai;");
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_ad;");
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_au;");
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_fts_ai;");
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_fts_ad;");
        fts_exec(core->db, "DROP TRIGGER IF EXISTS clips_fts_au;");

        fts_exec(core->db, "DROP TABLE IF EXISTS clips_fts;");
        fts_exec(core->db, "DROP VIEW IF EXISTS clips_fts_view;");

        if (!fts_exec(core->db,
                      "CREATE VIEW clips_fts_view AS "
                      "SELECT id, CAST(id AS TEXT) AS id_text, "
                      "COALESCE(preview, '') AS preview, "
                      "CASE WHEN type IN (2, 3) OR "
                      "(type = 5 AND COALESCE(mime_type, '') <> '" CS_MIME_MULTI_URL "') "
                      "THEN '' ELSE COALESCE(text, '') END AS text, "
                      "COALESCE(mime_type, '') AS mime_type "
                      "FROM clips;")) return 0;

        if (!fts_exec(core->db,
                      "CREATE VIRTUAL TABLE clips_fts USING fts5("
                      "id_text, preview, text, mime_type, "
                      "content='clips_fts_view', content_rowid='id', "
                      "tokenize='trigram'"
                      ");")) return 0;

        if (!fts_exec(core->db,
                      "CREATE TRIGGER clips_fts_ai AFTER INSERT ON clips BEGIN "
                      "  INSERT INTO clips_fts(rowid, id_text, preview, text, mime_type) "
                      "  VALUES (new.id, CAST(new.id AS TEXT), "
                      "          COALESCE(new.preview, ''), "
                      "          CASE WHEN new.type IN (2, 3) OR "
                      "                    (new.type = 5 AND COALESCE(new.mime_type, '') <> '" CS_MIME_MULTI_URL "') "
                      "               THEN '' ELSE COALESCE(new.text, '') END, "
                      "          COALESCE(new.mime_type, '')); "
                      "END;")) return 0;

        if (!fts_exec(core->db,
                      "CREATE TRIGGER clips_fts_ad AFTER DELETE ON clips BEGIN "
                      "  INSERT INTO clips_fts(clips_fts, rowid, id_text, preview, text, mime_type) "
                      "  VALUES ('delete', old.id, CAST(old.id AS TEXT), "
                      "          COALESCE(old.preview, ''), "
                      "          CASE WHEN old.type IN (2, 3) OR "
                      "                    (old.type = 5 AND COALESCE(old.mime_type, '') <> '" CS_MIME_MULTI_URL "') "
                      "               THEN '' ELSE COALESCE(old.text, '') END, "
                      "          COALESCE(old.mime_type, '')); "
                      "END;")) return 0;

        if (!fts_exec(core->db,
                      "CREATE TRIGGER clips_fts_au AFTER UPDATE ON clips BEGIN "
                      "  INSERT INTO clips_fts(clips_fts, rowid, id_text, preview, text, mime_type) "
                      "  VALUES ('delete', old.id, CAST(old.id AS TEXT), "
                      "          COALESCE(old.preview, ''), "
                      "          CASE WHEN old.type IN (2, 3) OR "
                      "                    (old.type = 5 AND COALESCE(old.mime_type, '') <> '" CS_MIME_MULTI_URL "') "
                      "               THEN '' ELSE COALESCE(old.text, '') END, "
                      "          COALESCE(old.mime_type, '')); "
                      "  INSERT INTO clips_fts(rowid, id_text, preview, text, mime_type) "
                      "  VALUES (new.id, CAST(new.id AS TEXT), "
                      "          COALESCE(new.preview, ''), "
                      "          CASE WHEN new.type IN (2, 3) OR "
                      "                    (new.type = 5 AND COALESCE(new.mime_type, '') <> '" CS_MIME_MULTI_URL "') "
                      "               THEN '' ELSE COALESCE(new.text, '') END, "
                      "          COALESCE(new.mime_type, '')); "
                      "END;")) return 0;

        core->fts_ready = 1;
        return cs_core_fts_sync(core);
    }

    core->fts_ready = 1;
    return 1;
}

static inline int utf8_char_len(const unsigned char *p) {
    if      ((*p & 0x80) == 0x00) return 1;
    else if ((*p & 0xE0) == 0xC0) return 2;
    else if ((*p & 0xF0) == 0xE0) return 3;
    else if ((*p & 0xF8) == 0xF0) return 4;
    return 1;
}

static inline uint32_t utf8_decode(const unsigned char **p, size_t len) {
    if (len == 0) return 0;
    unsigned char b = **p;
    uint32_t cp;
    int n;
    if      ((b & 0x80) == 0x00) { (*p)++; return b; }
    else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F;   n = 2; }
    else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F;   n = 3; }
    else if ((b & 0xF8) == 0xF0) { cp = b & 0x07;   n = 4; }
    else                         { (*p)++; return 0xFFFD; }
    if ((size_t)n > len) { (*p)++; return 0xFFFD; }
    for (int i = 1; i < n; i++) {
        if (((*p)[i] & 0xC0) != 0x80) { (*p)++; return 0xFFFD; }
        cp = (cp << 6) | ((*p)[i] & 0x3F);
    }
    *p += n;
    return cp;
}

static inline uint32_t cp_tolower(uint32_t cp) {
    if (cp < 0x80) {
        return (cp >= 'A' && cp <= 'Z') ? cp + 32 : cp;
    }
    if (cp >= 0xC0 && cp <= 0xD6)         return cp + 32;
    if (cp >= 0xD8 && cp <= 0xDE)         return cp + 32;
    if (cp >= 0x0100 && cp <= 0x012E && (cp & 1) == 0) return cp + 1;
    if (cp >= 0x0130 && cp <= 0x0136 && (cp & 1) == 0) return cp + 1;
    if (cp >= 0x0139 && cp <= 0x0148 && (cp & 1) == 1) return cp + 1;
    if (cp >= 0x014A && cp <= 0x0177 && (cp & 1) == 0) return cp + 1;
    if (cp == 0x0178) return 0x00FF;
    if (cp >= 0x0179 && cp <= 0x017E && (cp & 1) == 1) return cp + 1;
    return cp;
}

static int utf8_to_cps_n(const char *src, size_t src_len, uint32_t *out, int cap) {
    if (!out || cap <= 0) return 0;
    if (!src || src_len == 0) {
        out[0] = 0;
        return 0;
    }

    const unsigned char *p = (const unsigned char *)src;
    const unsigned char *end = p + src_len;
    int n = 0;
    while (p < end && n < cap - 1) {
        uint32_t cp = utf8_decode(&p, (size_t)(end - p));
        out[n++] = cp_tolower(cp);
    }
    out[n] = 0;
    return n;
}

int cs_utf8_to_cps(const char *src, uint32_t *out, int cap) {
    if (!src) {
        if (out && cap > 0) out[0] = 0;
        return 0;
    }
    return utf8_to_cps_n(src, strlen(src), out, cap);
}

int cs_fuzzy_score_cps(const uint32_t *needle, int nlen,
                       const uint32_t *hay, int hlen,
                       const char *hay_utf8,
                       int *match_pos_out, int *match_len_out,
                       int *match_count_out)
{
    if (nlen == 0) return 1;
    if (hlen == 0 || nlen > hlen) return 0;

    /* Fast O(hlen) subsequence check first: rejects non-matching items without
     * running the O(hlen * nlen) exact substring scan. */
    int positions[CS_FUZZY_MAX_CP];
    int ni = 0, hi = 0;
    uint32_t target = needle[0];
    while (hi < hlen) {
        if (hay[hi] == target) {
            positions[ni++] = hi;
            if (ni == nlen) break;
            target = needle[ni];
        }
        hi++;
    }
    if (ni < nlen) return 0;

    int exact_bonus = 0;
    if (positions[nlen - 1] - positions[0] == nlen - 1) {
        exact_bonus = 2000;
    } else {
        uint32_t first = needle[0];
        int limit = hlen - nlen;
        for (int h = positions[0]; h <= limit; h++) {
            if (hay[h] != first) continue;
            int ok = 1;
            for (int i = 1; i < nlen; i++) {
                if (hay[h + i] != needle[i]) { ok = 0; break; }
            }
            if (ok) { exact_bonus = 2000; break; }
        }
    }

    int score = exact_bonus + nlen * 10;

    for (int i = 1; i < nlen; i++)
        if (positions[i] == positions[i - 1] + 1) score += 100;

    for (int i = 0; i < nlen; i++) {
        int p = positions[i];
        if (p == 0 || hay[p - 1] == ' ' || hay[p - 1] == '/' ||
            hay[p - 1] == '-' || hay[p - 1] == '_' || hay[p - 1] == '.')
            score += 500;
    }

    int span = positions[nlen - 1] - positions[0] + 1;
    score -= (span - nlen);

    if (positions[nlen - 1] - positions[0] == nlen - 1) score += 1000;

    if (match_pos_out && match_len_out && match_count_out && hay_utf8) {
        int last_cp = positions[nlen - 1] + 1;
        if (last_cp > hlen) last_cp = hlen;
        if (last_cp > CS_FUZZY_MAX_CP) last_cp = CS_FUZZY_MAX_CP;

        int byte_off[CS_FUZZY_MAX_CP + 1];
        const unsigned char *p = (const unsigned char *)hay_utf8;
        int ci = 0;
        while (*p && ci < last_cp) {
            byte_off[ci] = (int)(p - (const unsigned char *)hay_utf8);
            p += utf8_char_len(p);
            ci++;
        }
        byte_off[ci] = (int)(p - (const unsigned char *)hay_utf8);

        int mc = 0;
        int i = 0;
        while (i < nlen && mc < 64) {
            int start_cp = positions[i];
            int end_cp   = start_cp;

            while (i + 1 < nlen && positions[i + 1] == positions[i] + 1) {
                i++;
                end_cp = positions[i];
            }

            if (start_cp <= ci && end_cp + 1 <= ci) {
                match_pos_out[mc] = byte_off[start_cp];
                match_len_out[mc] = byte_off[end_cp + 1] - byte_off[start_cp];
                mc++;
            }

            i++;
        }

        *match_count_out = mc;
    }

    return score > 0 ? score : 1;
}

static int cs_core_arena_append(CsCore *core, const char *utf8, size_t utf8_len,
                                int max_cps, uint32_t *out_off, int *out_len) {
    uint32_t tmp[CS_FUZZY_MAX_CP];
    int cap = max_cps < CS_FUZZY_MAX_CP ? max_cps : CS_FUZZY_MAX_CP;
    int len = utf8_to_cps_n(utf8, utf8_len, tmp, cap);

    if (len == 0) {
        *out_off = 0;
        *out_len = 0;
        return 1;
    }

    size_t needed = core->cp_arena_len + (size_t)len;
    if (needed > core->cp_arena_cap) {
        size_t new_cap = core->cp_arena_cap ? core->cp_arena_cap : 8192U;
        while (new_cap < needed) {
            if (new_cap > SIZE_MAX / 2U) return 0;
            new_cap *= 2U;
        }
        uint32_t *new_arena = realloc(core->cp_arena, new_cap * sizeof(uint32_t));
        if (!new_arena) return 0;
        core->cp_arena = new_arena;
        core->cp_arena_cap = new_cap;
    }

    *out_off = (uint32_t)core->cp_arena_len;
    *out_len = len;
    memcpy(core->cp_arena + core->cp_arena_len, tmp, (size_t)len * sizeof(uint32_t));
    core->cp_arena_len += (size_t)len;
    return 1;
}

static int cmp_clips_score(const void *a, const void *b) {
    const Clip *ca = (const Clip *)a;
    const Clip *cb = (const Clip *)b;
    if (cb->starred != ca->starred)
        return cb->starred - ca->starred;
    if (cb->fuzzy_score != ca->fuzzy_score)
        return cb->fuzzy_score - ca->fuzzy_score;
    if (cb->timestamp != ca->timestamp)
        return (cb->timestamp > ca->timestamp) ? 1 : -1;
    if (cb->id != ca->id)
        return (cb->id > ca->id) ? 1 : -1;
    return 0;
}

static int cs_core_read_data_version(sqlite3 *db, int64_t *out_ver) {
    if (!db || !out_ver) return 0;

    sqlite3_stmt *stmt = NULL;
    int ok = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA data_version;", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            *out_ver = sqlite3_column_int64(stmt, 0);
            ok = 1;
        }
        sqlite3_finalize(stmt);
    }
    return ok;
}

static int cs_core_reload_db(CsCore *core) {
    if (!core || !core->db) return 0;

    int64_t now_ms = cs_monotonic_ms();
    if (now_ms >= core->next_expiry_cleanup_ms) {
        cs_db_delete_expired_clips(core->db, (int64_t)time(NULL));
        core->next_expiry_cleanup_ms = now_ms + 1000;
    }

    /* Snapshot PRAGMA data_version and local total_changes BEFORE reading rows
     * so any concurrent commit by the daemon is guaranteed to trigger a reload
     * on the next sync. */
    int64_t data_ver = 0;
    int has_ver = cs_core_read_data_version(core->db, &data_ver);
    int local_changes = sqlite3_total_changes(core->db);

    const char *sql_all =
        "SELECT id, type, preview, mime_type, timestamp, starred, pinned_at, "
        "       generated, expires_at "
        "FROM clips "
        "ORDER BY starred DESC, "
        "CASE WHEN starred THEN pinned_at END ASC, "
        "CASE WHEN starred THEN id END ASC, "
        "CASE WHEN starred = 0 THEN timestamp END DESC, "
        "CASE WHEN starred = 0 THEN id END DESC;";
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(core->db, sql_all, -1, &stmt, NULL) != SQLITE_OK)
        return 0;

    cs_core_free_cached_strings(core);

    if (!core->all_clips) {
        core->all_cap = 256;
        core->all_clips = calloc((size_t)core->all_cap, sizeof(CsCachedClip));
        if (!core->all_clips) {
            core->all_cap = 0;
            sqlite3_finalize(stmt);
            return 0;
        }
    }

    int64_t min_exp = 0;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (core->all_count >= core->all_cap) {
            int next_cap = core->all_cap * 2;
            CsCachedClip *tmp = realloc(core->all_clips,
                                        (size_t)next_cap * sizeof(CsCachedClip));
            if (!tmp) break;
            core->all_clips = tmp;
            core->all_cap = next_cap;
        }

        CsCachedClip *cc = &core->all_clips[core->all_count];
        memset(cc, 0, sizeof(*cc));

        Clip *c        = &cc->clip;
        c->id          = sqlite3_column_int64(stmt, 0);
        c->type        = sqlite3_column_int(stmt, 1);
        c->timestamp   = sqlite3_column_int64(stmt, 4);
        c->starred     = sqlite3_column_int(stmt, 5);
        c->pinned_at   = sqlite3_column_int64(stmt, 6);
        c->generated   = sqlite3_column_int(stmt, 7);
        c->expires_at  = sqlite3_column_int64(stmt, 8);

        if (c->expires_at > 0 && (min_exp == 0 || c->expires_at < min_exp))
            min_exp = c->expires_at;

        const char *prev = (const char *)sqlite3_column_text(stmt, 2);
        const char *src  = (prev && prev[0]) ? prev : "";
        size_t prev_len = strlen(src);
        if (prev_len > CS_PREVIEW_LEN) prev_len = CS_PREVIEW_LEN;

        c->preview = malloc(prev_len + 1);
        if (c->preview) {
            memcpy(c->preview, src, prev_len);
            c->preview[prev_len] = '\0';
        } else {
            c->preview = strdup("");
            prev_len = 0;
        }

        if (c->preview) {
            for (char *p = c->preview; *p; p++)
                if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
        }

        const char *mime = (const char *)sqlite3_column_text(stmt, 3);
        const char *mime_src = mime ? mime : "";
        size_t mime_len = strlen(mime_src);
        c->mime_type = malloc(mime_len + 1);
        if (c->mime_type) {
            memcpy(c->mime_type, mime_src, mime_len + 1);
        } else {
            c->mime_type = strdup("");
            mime_len = 0;
        }

        cs_core_arena_append(core, c->preview ? c->preview : "", prev_len,
                             CS_FUZZY_MAX_CP, &cc->preview_cp_off, &cc->preview_cp_len);
        cs_core_arena_append(core, c->mime_type ? c->mime_type : "", mime_len,
                             256, &cc->mime_cp_off, &cc->mime_cp_len);

        char id_str[32];
        int id_len = snprintf(id_str, sizeof(id_str), "%" PRId64, c->id);
        if (id_len < 0) id_len = 0;
        cc->id_cp_len = utf8_to_cps_n(id_str, (size_t)id_len, cc->id_cps, 24);

        core->all_count++;
    }

    sqlite3_finalize(stmt);

    core->total_clips = core->all_count;
    core->active_clip_id = (int64_t)cs_db_get_active_clip_id(core->db);
    core->min_expires_at = min_exp;
    core->cached_data_version = has_ver ? data_ver : -1;
    core->cached_total_changes = local_changes;
    core->cache_valid = 1;
    core->cache_dirty = 0;
    return 1;
}

static int cs_core_rebuild_view(CsCore *core, const char *query) {
    if (!query) query = "";

    if (core->all_count > core->view_cap) {
        int next_cap = core->view_cap ? core->view_cap : 256;
        while (next_cap < core->all_count) next_cap *= 2;
        Clip *tmp = realloc(core->view, (size_t)next_cap * sizeof(Clip));
        if (!tmp) return 0;
        core->view = tmp;
        core->view_cap = next_cap;
    }

    if (query[0] == '\0') {
        for (int i = 0; i < core->all_count; i++) {
            core->view[i] = core->all_clips[i].clip;
        }
        core->view_count = core->all_count;
    } else {
        uint32_t ncp[CS_FUZZY_MAX_CP];
        int nlen = cs_utf8_to_cps(query, ncp, CS_FUZZY_MAX_CP);

        if (nlen == 0) {
            for (int i = 0; i < core->all_count; i++) {
                core->view[i] = core->all_clips[i].clip;
                core->view[i].fuzzy_score = 1;
            }
            core->view_count = core->all_count;
        } else {
            int kept = 0;
            const uint32_t *arena = core->cp_arena;

            for (int i = 0; i < core->all_count; i++) {
                const CsCachedClip *cc = &core->all_clips[i];
                int tmp_pos[64], tmp_len[64], tmp_cnt = 0;

                const uint32_t *prev_cps =
                    (cc->preview_cp_len > 0 && arena) ? (arena + cc->preview_cp_off) : NULL;
                int s_prev = cs_fuzzy_score_cps(ncp, nlen, prev_cps, cc->preview_cp_len,
                                                cc->clip.preview ? cc->clip.preview : "",
                                                tmp_pos, tmp_len, &tmp_cnt);

                const uint32_t *mime_cps =
                    (cc->mime_cp_len > 0 && arena) ? (arena + cc->mime_cp_off) : NULL;
                int s_mime = cs_fuzzy_score_cps(ncp, nlen, mime_cps, cc->mime_cp_len,
                                                NULL, NULL, NULL, NULL);

                int s_id = cs_fuzzy_score_cps(ncp, nlen, cc->id_cps, cc->id_cp_len,
                                              NULL, NULL, NULL, NULL);

                int total = s_prev * 2 + s_mime + s_id;
                if (total <= 0) continue;

                Clip *dst = &core->view[kept];
                *dst = cc->clip;
                dst->fuzzy_score = total;
                if (s_prev > 0 && tmp_cnt > 0) {
                    memcpy(dst->match_pos, tmp_pos, (size_t)tmp_cnt * sizeof(int));
                    memcpy(dst->match_len, tmp_len, (size_t)tmp_cnt * sizeof(int));
                    dst->match_count = tmp_cnt;
                } else {
                    dst->match_count = 0;
                }
                kept++;
            }

            core->view_count = kept;
            if (kept > 1)
                qsort(core->view, (size_t)kept, sizeof(Clip), cmp_clips_score);
        }
    }

    snprintf(core->last_query, sizeof(core->last_query), "%s", query);
    core->view_valid = 1;
    return 1;
}

void cs_core_invalidate(CsCore *core) {
    if (!core) return;
    core->cache_dirty = 1;
}

int cs_core_sync(CsCore *core, const char *search_query,
                 int force_db_reload, int *out_changed) {
    if (out_changed) *out_changed = 0;
    if (!core || !core->db) return 0;
    if (!search_query) search_query = "";

    /* Only run expiration DELETE when an item in the cache is actually due. */
    if (core->cache_valid && core->min_expires_at > 0) {
        int64_t now_ms = cs_monotonic_ms();
        if (now_ms >= core->next_expiry_cleanup_ms) {
            int64_t now_sec = (int64_t)time(NULL);
            if (now_sec >= core->min_expires_at) {
                int deleted = cs_db_delete_expired_clips(core->db, now_sec);
                if (deleted > 0)
                    core->cache_dirty = 1;
                core->next_expiry_cleanup_ms = now_ms + 1000;
            }
        }
    }

    int need_db_reload = force_db_reload || !core->cache_valid || core->cache_dirty;

    if (!need_db_reload) {
        int local_changes = sqlite3_total_changes(core->db);
        if (local_changes != core->cached_total_changes) {
            need_db_reload = 1;
        } else {
            int64_t data_ver = 0;
            if (!cs_core_read_data_version(core->db, &data_ver) ||
                data_ver != core->cached_data_version) {
                need_db_reload = 1;
            }
        }
    }

    int query_changed = !core->view_valid || strcmp(search_query, core->last_query) != 0;

    if (!need_db_reload && !query_changed) {
        return 1;
    }

    if (need_db_reload) {
        if (!cs_core_reload_db(core))
            return 0;
    }

    if (!cs_core_rebuild_view(core, search_query))
        return 0;

    if (out_changed) *out_changed = 1;
    return 1;
}

const char *cs_type_label(int type) {
    switch (type) {
        case CS_TYPE_TEXT:   return "TEXT  ";
        case CS_TYPE_IMAGE:  return "IMAGE ";
        case CS_TYPE_FILE:   return "FILE  ";
        case CS_TYPE_FOLDER: return "FOLDER";
        case CS_TYPE_URL:    return "URL   ";
        case CS_TYPE_MULTI:  return "MULTI ";
        default:             return "???   ";
    }
}

int cs_clip_is_multi_url(const Clip *c) {
    return c && c->type == CS_TYPE_MULTI &&
           cs_mime_is_multi_url(c->mime_type);
}

int cs_text_is_only_whitespace(const char *text) {
    if (!text || !text[0]) return 1;

    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' &&
            *p != '\f' && *p != '\v')
            return 0;
    }

    return 1;
}

static int db_count_all(sqlite3 *db, int fallback) {
    sqlite3_stmt *stmt = NULL;
    int count = 0;

    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM clips;", -1, &stmt, NULL) != SQLITE_OK)
        return fallback;

    if (sqlite3_step(stmt) == SQLITE_ROW)
        count = sqlite3_column_int(stmt, 0);

    sqlite3_finalize(stmt);
    return count;
}

int cs_core_delete_clip(CsCore *core, int64_t id) {
    if (!core || !core->db) return 0;

    sqlite3_stmt *stmt = NULL;
    const char *sql = "DELETE FROM clips WHERE id = ?;";
    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_int64(stmt, 1, id);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    core->cache_dirty = 1;
    return 1;
}

int cs_core_delete_all_unpinned(CsCore *core) {
    if (!core || !core->db) return 0;

    char *err = NULL;
    if (sqlite3_exec(core->db, "DELETE FROM clips WHERE starred = 0;", NULL, NULL, &err) != SQLITE_OK) {
        sqlite3_free(err);
        return 0;
    }

    cs_core_fts_sync(core);
    if (db_count_all(core->db, core->total_clips) == 0) {
        sqlite3_exec(core->db,
            "DELETE FROM sqlite_sequence WHERE name='clips';",
            NULL, NULL, NULL);
    }
    core->cache_dirty = 1;
    return 1;
}

int cs_core_count_pinned_clips(CsCore *core) {
    if (!core || !core->db) return 0;

    sqlite3_stmt *stmt = NULL;
    int count = 0;

    if (sqlite3_prepare_v2(core->db,
        "SELECT COUNT(*) FROM clips WHERE starred = 1;",
        -1, &stmt, NULL) != SQLITE_OK) {
        return 0;
    }

    if (sqlite3_step(stmt) == SQLITE_ROW)
        count = sqlite3_column_int(stmt, 0);

    sqlite3_finalize(stmt);
    return count;
}

int cs_core_toggle_pin(CsCore *core, int64_t id, int max_pins, int *out_pinned) {
    if (out_pinned) *out_pinned = 0;
    if (!core || !core->db || id < 0) return -1;

    sqlite3_stmt *stmt = NULL;
    int currently_pinned = -1;
    if (sqlite3_prepare_v2(core->db,
        "SELECT starred FROM clips WHERE id = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        if (sqlite3_step(stmt) == SQLITE_ROW)
            currently_pinned = sqlite3_column_int(stmt, 0) != 0;
        sqlite3_finalize(stmt);
    }
    if (currently_pinned < 0) return -1;

    if (!currently_pinned && max_pins > 0 && cs_core_count_pinned_clips(core) >= max_pins)
        return 0;

    stmt = NULL;
    if (currently_pinned) {
        if (sqlite3_prepare_v2(core->db,
            "UPDATE clips SET starred = 0, pinned_at = 0 WHERE id = ?;",
            -1, &stmt, NULL) != SQLITE_OK) {
            return -1;
        }
        sqlite3_bind_int64(stmt, 1, id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (out_pinned) *out_pinned = 0;
    } else {
        if (sqlite3_prepare_v2(core->db,
            "UPDATE clips "
            "SET starred = 1, "
            "    pinned_at = (SELECT COALESCE(MAX(pinned_at), 0) + 1 FROM clips) "
            "WHERE id = ?;",
            -1, &stmt, NULL) != SQLITE_OK) {
            return -1;
        }
        sqlite3_bind_int64(stmt, 1, id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (out_pinned) *out_pinned = 1;
    }

    core->cache_dirty = 1;
    return 1;
}

void cs_core_touch_clip(CsCore *core, int64_t id) {
    if (!core || !core->db) return;

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "UPDATE clips SET timestamp = CAST(strftime('%s', 'now') AS INTEGER) WHERE id = ?;";
    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        core->cache_dirty = 1;
    }
}

int cs_core_clip_exists(CsCore *core, int64_t id) {
    if (!core || !core->db || id < 0) return 0;

    sqlite3_stmt *stmt = NULL;
    int exists = 0;
    if (sqlite3_prepare_v2(core->db,
        "SELECT 1 FROM clips WHERE id = ? LIMIT 1;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        exists = sqlite3_step(stmt) == SQLITE_ROW;
        sqlite3_finalize(stmt);
    }
    return exists;
}

int cs_core_get_type(CsCore *core, int64_t id) {
    if (!core || !core->db) return -1;

    sqlite3_stmt *stmt = NULL;
    int type = -1;
    if (sqlite3_prepare_v2(core->db, "SELECT type FROM clips WHERE id=?;", -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        if (sqlite3_step(stmt) == SQLITE_ROW) type = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
    }
    return type;
}

int64_t cs_core_get_latest_clip_id(CsCore *core) {
    if (!core || !core->db) return -1;

    sqlite3_stmt *stmt = NULL;
    int64_t id = -1;

    if (sqlite3_prepare_v2(core->db,
        "SELECT id FROM clips ORDER BY timestamp DESC, id DESC LIMIT 1;",
        -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW)
            id = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }

    return id;
}

char *cs_core_get_text_alloc(CsCore *core, int64_t id) {
    if (!core || !core->db) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *res = NULL;
    if (sqlite3_prepare_v2(core->db, "SELECT text FROM clips WHERE id=?;", -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *txt = (const char *)sqlite3_column_text(stmt, 0);
            if (txt) res = strdup(txt);
        }
        sqlite3_finalize(stmt);
    }
    return res;
}

static char *cs_text_preview_alloc(const char *text) {
    if (!text || !text[0]) return strdup("(empty)");

    char tmp[128] = {0};
    size_t j = 0;
    size_t i = 0;

    for (; text[i] && j < 120; i++) {
        unsigned char c = (unsigned char)text[i];
        tmp[j++] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : (char)c;
    }

    char buf[256];
    snprintf(buf, sizeof(buf), "%s%s", tmp, text[i] ? "…" : "");
    return strdup(buf);
}

int cs_core_update_text_clip(CsCore *core, int64_t id, const char *text) {
    if (!core || !core->db || id < 0 || !text || !text[0]) return 0;

    char *preview = cs_text_preview_alloc(text);
    if (!preview) return 0;

    sqlite3_stmt *stmt = NULL;
    int ok = 0;

    if (sqlite3_prepare_v2(core->db,
        "UPDATE clips SET type = ?, text = ?, blob = NULL, "
        "mime_type = ?, preview = ? WHERE id = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, CS_TYPE_TEXT);
        sqlite3_bind_text(stmt, 2, text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, "text/plain;charset=utf-8", -1, SQLITE_STATIC);
        sqlite3_bind_text(stmt, 4, preview, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 5, id);

        if (sqlite3_step(stmt) == SQLITE_DONE)
            ok = sqlite3_changes(core->db) > 0;

        sqlite3_finalize(stmt);
    }

    free(preview);
    if (ok) {
        cs_core_fts_sync(core);
        core->cache_dirty = 1;
    }
    return ok;
}

void cs_core_clear_edited_text_guard(CsCore *core) {
    if (!core || !core->db) return;

    sqlite3_exec(core->db,
        "DELETE FROM app_state WHERE key IN "
        "('edited_text_guard_text', 'edited_text_guard_id', "
        " 'edited_text_guard_time');",
        NULL, NULL, NULL);
}

int cs_core_set_edited_text_guard(CsCore *core, int64_t id, const char *text) {
    if (!core || !core->db || id < 0 || !text || !text[0]) return 0;

    cs_core_clear_edited_text_guard(core);

    sqlite3_stmt *stmt = NULL;
    int ok = 0;
    char id_buf[32];
    char time_buf[32];
    snprintf(id_buf, sizeof(id_buf), "%" PRId64, id);
    snprintf(time_buf, sizeof(time_buf), "%" PRId64, (int64_t)time(NULL));

    if (sqlite3_prepare_v2(core->db,
        "INSERT OR REPLACE INTO app_state(key, value) VALUES"
        "('edited_text_guard_text', ?),"
        "('edited_text_guard_id', ?),"
        "('edited_text_guard_time', ?);",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, id_buf, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, time_buf, -1, SQLITE_TRANSIENT);
        ok = sqlite3_step(stmt) == SQLITE_DONE;
        sqlite3_finalize(stmt);
    }

    return ok;
}

char *cs_core_get_mime_type_alloc(CsCore *core, int64_t id) {
    if (!core || !core->db) return NULL;

    sqlite3_stmt *stmt = NULL;
    char *res = NULL;
    if (sqlite3_prepare_v2(core->db, "SELECT mime_type FROM clips WHERE id=?;", -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, id);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const char *mime = (const char *)sqlite3_column_text(stmt, 0);
            if (mime) res = strdup(mime);
        }
        sqlite3_finalize(stmt);
    }
    return res;
}

int64_t cs_core_get_generated_url_expires_at(CsCore *core, const char *url) {
    if (!core || !core->db || !url || !url[0]) return 0;

    sqlite3_stmt *stmt = NULL;
    int64_t expires_at = 0;

    if (sqlite3_prepare_v2(core->db,
        "SELECT COALESCE(MAX(expires_at), 0) "
        "FROM clips "
        "WHERE type = ? AND generated = 1 AND expires_at > 0 AND text = ?;",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_int(stmt, 1, CS_TYPE_URL);
        sqlite3_bind_text(stmt, 2, url, -1, SQLITE_TRANSIENT);

        if (sqlite3_step(stmt) == SQLITE_ROW)
            expires_at = sqlite3_column_int64(stmt, 0);

        sqlite3_finalize(stmt);
    }

    return expires_at;
}

void cs_core_set_opened_paths_guard(CsCore *core, const char *const *paths, int count) {
    if (!core || !core->db || !paths || count <= 0) return;

    size_t total = 1;
    int valid = 0;
    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        size_t len = strlen(paths[i]);
        if (len > SIZE_MAX - total - 1) return;
        total += len + (valid > 0 ? 1U : 0U);
        valid++;
    }
    if (valid <= 0) return;

    char *joined = malloc(total);
    if (!joined) return;

    size_t pos = 0;
    int written = 0;
    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) continue;
        if (written > 0) joined[pos++] = '\n';
        size_t len = strlen(paths[i]);
        memcpy(joined + pos, paths[i], len);
        pos += len;
        written++;
    }
    joined[pos] = '\0';

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(core->db,
        "REPLACE INTO app_state(key, value) VALUES('opened_path_guard', ?);",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, joined, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    char ts[32];
    snprintf(ts, sizeof(ts), "%" PRId64, (int64_t)time(NULL));
    stmt = NULL;

    if (sqlite3_prepare_v2(core->db,
        "REPLACE INTO app_state(key, value) VALUES('opened_path_guard_time', ?);",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, ts, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    free(joined);
}

void cs_core_set_opened_path_guard(CsCore *core, const char *path) {
    const char *paths[1] = { path };
    cs_core_set_opened_paths_guard(core, paths, 1);
}

void cs_core_clear_multi_url_guard(CsCore *core) {
    if (!core || !core->db) return;

    sqlite3_exec(core->db,
        "DELETE FROM app_state WHERE key IN "
        "('multi_url_guard_text', 'multi_url_guard_time');",
        NULL, NULL, NULL);
}

void cs_core_set_multi_url_guard(CsCore *core, const char *text) {
    if (!core || !core->db || !text || !text[0]) return;

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(core->db,
        "REPLACE INTO app_state(key, value) VALUES('multi_url_guard_text', ?);",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, text, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }

    char ts[32];
    snprintf(ts, sizeof(ts), "%" PRId64, (int64_t)time(NULL));
    stmt = NULL;

    if (sqlite3_prepare_v2(core->db,
        "REPLACE INTO app_state(key, value) VALUES('multi_url_guard_time', ?);",
        -1, &stmt, NULL) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, ts, -1, SQLITE_TRANSIENT);
        sqlite3_step(stmt);
        sqlite3_finalize(stmt);
    }
}

int cs_clipboard_pipe(const void *buf, int nbytes,
                      const char *use_mime,
                      const char *wayland_display,
                      const char *x_display)
{
    int pfd[2];
    if (pipe(pfd) < 0) return 0;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 0;
    }

    if (pid == 0) {
        close(pfd[1]);
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);

        if (wayland_display) {
            execlp("wl-copy", "wl-copy", "--type", use_mime, (char *)NULL);
        }
        if (x_display) {
            execlp("xclip", "xclip", "-selection", "clipboard", "-target", use_mime, (char *)NULL);
        }
        _exit(127);
    }

    close(pfd[0]);
    const char *p = (const char *)buf;
    int rem = nbytes;
    while (rem > 0) {
        ssize_t n = write(pfd[1], p, (size_t)rem);
        if (n <= 0) break;
        p += n;
        rem -= (int)n;
    }
    close(pfd[1]);

    int status = 0;
    waitpid(pid, &status, 0);
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 1 : 0;
}

int cs_is_file_payload_header_line(const char *line) {
    if (!line) return 0;

    return strcmp(line, "copy") == 0 ||
           strcmp(line, "cut") == 0 ||
           strcmp(line, "x-special/nautilus-clipboard") == 0 ||
           strcmp(line, "x-special/gnome-copied-files") == 0;
}

char *cs_trim_file_line(char *line) {
    if (!line) return NULL;

    while (*line == ' ' || *line == '\t' ||
           *line == '"' || *line == '\'' ||
           *line == '[' || *line == ']'  ||
           *line == ',') {
        line++;
    }

    size_t len = strlen(line);
    while (len > 0) {
        char last = line[len - 1];
        if (last == ' ' || last == '\t' || last == '\r' ||
            last == '"' || last == '\'' ||
            last == '[' || last == ']'  ||
            last == ',') {
            line[--len] = '\0';
        } else {
            break;
        }
    }

    return line;
}

static int cs_hex_value(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char *cs_percent_decode_alloc(const char *src) {
    if (!src) return NULL;

    size_t len = strlen(src);
    char *out = malloc(len + 1);
    if (!out) return NULL;

    size_t j = 0;
    for (size_t i = 0; i < len; i++) {
        if (src[i] == '%' && i + 2 < len) {
            int hi = cs_hex_value((unsigned char)src[i + 1]);
            int lo = cs_hex_value((unsigned char)src[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out[j++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out[j++] = src[i];
    }

    out[j] = '\0';
    return out;
}

char *cs_file_line_to_path_alloc(const char *line) {
    if (!line || !line[0]) return NULL;

    const char *path = line;

    if (strncmp(path, "file://localhost/", 17) == 0) {
        path += strlen("file://localhost");
    } else if (strncmp(path, "file://", 7) == 0) {
        path += 7;
    }

    return cs_percent_decode_alloc(path);
}

char *cs_build_gnome_file_payload(const char *raw_text, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!raw_text || !raw_text[0]) return NULL;

    size_t raw_len  = strlen(raw_text);
    size_t buf_sz   = raw_len * 8 + 64;
    char  *payload  = malloc(buf_sz);
    if (!payload) return NULL;

    size_t pos = 0;
    memcpy(payload, "copy\n", 5);
    pos = 5;

    char *copy = strdup(raw_text);
    if (!copy) { free(payload); return NULL; }

    char *saveptr = NULL;
    char *line = strtok_r(copy, "\n", &saveptr);
    while (line) {
        line = cs_trim_file_line(line);

        if (!line || !line[0] || cs_is_file_payload_header_line(line)) {
            line = strtok_r(NULL, "\n", &saveptr);
            continue;
        }

        size_t llen = strlen(line);
        const char *uri_prefix = "file://";
        int already_uri = (strncmp(line, uri_prefix, 7) == 0);

        if (already_uri) {
            if (pos + llen + 2 > buf_sz) {
                buf_sz = pos + llen + 64;
                char *tmp = realloc(payload, buf_sz);
                if (!tmp) { free(copy); free(payload); return NULL; }
                payload = tmp;
            }

            memcpy(payload + pos, line, llen);
            pos += llen;
        } else {
            const char *hex = "0123456789ABCDEF";
            size_t need = pos + 7 + llen * 3 + 2;
            if (need > buf_sz) {
                buf_sz = need + 64;
                char *tmp = realloc(payload, buf_sz);
                if (!tmp) { free(copy); free(payload); return NULL; }
                payload = tmp;
            }

            memcpy(payload + pos, uri_prefix, 7);
            pos += 7;
            for (const unsigned char *u = (const unsigned char *)line; *u; u++) {
                unsigned char c = *u;
                if (c == '/' ||
                    (c >= 'A' && c <= 'Z') ||
                    (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') ||
                    c == '-' || c == '.' || c == '_' || c == '~') {
                    payload[pos++] = (char)c;
                } else {
                    payload[pos++] = '%';
                    payload[pos++] = hex[c >> 4];
                    payload[pos++] = hex[c & 0x0f];
                }
            }
        }

        payload[pos++] = '\n';
        line = strtok_r(NULL, "\n", &saveptr);
    }

    free(copy);

    if (pos > 5 && payload[pos - 1] == '\n') pos--;

    payload[pos] = '\0';
    if (out_len) *out_len = pos;

    if (pos <= 5) {
        free(payload);
        return NULL;
    }

    return payload;
}

int cs_core_clipboard_set(CsCore *core, int64_t id, int type, const char *mime_type) {
    if (!core || !core->db) return 0;

    const char *sql =
        (type == CS_TYPE_IMAGE)
        ? "SELECT blob FROM clips WHERE id = ?;"
        : "SELECT text FROM clips WHERE id = ?;";

    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_int64(stmt, 1, id);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return 0;
    }

    const void *data   = NULL;
    int         nbytes = 0;

    if (type == CS_TYPE_IMAGE) {
        data   = sqlite3_column_blob(stmt, 0);
        nbytes = sqlite3_column_bytes(stmt, 0);
    } else {
        data   = sqlite3_column_text(stmt, 0);
        nbytes = sqlite3_column_bytes(stmt, 0);
    }

    if (!data || nbytes <= 0) {
        sqlite3_finalize(stmt);
        return 0;
    }

    void *buf = malloc((size_t)nbytes + 1);
    if (!buf) { sqlite3_finalize(stmt); return 0; }
    memcpy(buf, data, (size_t)nbytes);
    ((char *)buf)[nbytes] = '\0';
    sqlite3_finalize(stmt);

    const char *wayland_display = getenv("WAYLAND_DISPLAY");
    const char *x_display       = getenv("DISPLAY");

    int ok = 0;

    if (type == CS_TYPE_MULTI && cs_mime_is_multi_url(mime_type)) {
        cs_core_set_multi_url_guard(core, (const char *)buf);
        ok = cs_clipboard_pipe(buf, nbytes, "text/plain;charset=utf-8",
                               wayland_display, x_display);
        if (!ok)
            cs_core_clear_multi_url_guard(core);

    } else if (type == CS_TYPE_FILE || type == CS_TYPE_FOLDER || type == CS_TYPE_MULTI) {
        size_t gnome_len = 0;
        char  *gnome_payload = cs_build_gnome_file_payload((const char *)buf, &gnome_len);

        if (gnome_payload) {
            ok = cs_clipboard_pipe(gnome_payload, (int)gnome_len,
                                   "x-special/gnome-copied-files",
                                   wayland_display, x_display);

            if (!ok) {
                const char *uri_start = strchr(gnome_payload, '\n');
                if (uri_start && uri_start[1]) {
                    uri_start++;
                    size_t uri_len = gnome_len - (size_t)(uri_start - gnome_payload);

                    ok = cs_clipboard_pipe(uri_start, (int)uri_len,
                                           "text/uri-list",
                                           wayland_display, x_display);
                }
            }

            free(gnome_payload);
        }

    } else if (type == CS_TYPE_IMAGE) {
        const char *use_mime = (mime_type && mime_type[0]) ? mime_type : "image/png";
        ok = cs_clipboard_pipe(buf, nbytes, use_mime, wayland_display, x_display);

    } else {
        const char *use_mime = (mime_type && mime_type[0]) ? mime_type : "text/plain";
        ok = cs_clipboard_pipe(buf, nbytes, use_mime, wayland_display, x_display);
    }

    if (ok) {
        cs_db_set_active_clip_id(core->db, id);
        core->cache_dirty = 1;
    }

    free(buf);
    return ok;
}

typedef struct {
    int64_t id;
    int type;
    char *mime_type;
} CsActivationCandidate;

int64_t cs_core_sync_clipboard_with_previous_active(CsCore *core) {
    if (!core || !core->db) return -1;

    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "SELECT id, type, COALESCE(mime_type, '') FROM clips "
        "ORDER BY CASE WHEN activation_seq > 0 THEN 0 ELSE 1 END, "
        "activation_seq DESC, timestamp DESC, id DESC;";

    if (sqlite3_prepare_v2(core->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        cs_db_set_active_clip_id(core->db, -1);
        core->cache_dirty = 1;
        return -1;
    }

    CsActivationCandidate *items = NULL;
    int count = 0;
    int cap = 0;

    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (count >= cap) {
            int next_cap = cap ? cap * 2 : 32;
            CsActivationCandidate *tmp = realloc(items,
                (size_t)next_cap * sizeof(*items));
            if (!tmp) break;
            items = tmp;
            cap = next_cap;
        }

        items[count].id = sqlite3_column_int64(stmt, 0);
        items[count].type = sqlite3_column_int(stmt, 1);
        const char *mime = (const char *)sqlite3_column_text(stmt, 2);
        items[count].mime_type = strdup(mime ? mime : "");
        if (!items[count].mime_type) break;
        count++;
    }
    sqlite3_finalize(stmt);

    int64_t restored_id = -1;
    for (int i = 0; i < count; i++) {
        if (cs_core_clipboard_set(core, items[i].id, items[i].type,
                                  items[i].mime_type ? items[i].mime_type : "")) {
            restored_id = items[i].id;
            break;
        }
    }

    for (int i = 0; i < count; i++)
        free(items[i].mime_type);
    free(items);

    if (restored_id < 0) {
        const char *wayland_display = getenv("WAYLAND_DISPLAY");
        const char *x_display = getenv("DISPLAY");
        cs_clipboard_pipe("", 0, "text/plain", wayland_display, x_display);
        cs_db_set_active_clip_id(core->db, -1);
        core->cache_dirty = 1;
    }

    return restored_id;
}

int64_t cs_core_sync_clipboard_if_active_was_deleted(CsCore *core, int64_t active_before) {
    if (active_before >= 0 && !cs_core_clip_exists(core, active_before))
        return cs_core_sync_clipboard_with_previous_active(core);
    return -1;
}
