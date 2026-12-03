/*
 * clipstar - A better GNOME clipboard manager
 *
 * Copyright (C) 2026 Ronan Neto <ronannetox@gmail.com>
 *
 * clipstar-ui.c - ncurses rendering, dialogs and interactive search.
 */

#include "clipstar-internal.h"

static void fmt_ts(int64_t ts, char *buf, size_t sz) {
    time_t t = (time_t)ts;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, sz, "%Y-%m-%d %H:%M", &tm);
}

void mvwaddstr_trunc(WINDOW *win, int y, int x, const char *str, int width) {
    if (width <= 0) return;
    wmove(win, y, x);

    mbstate_t st = {0};
    const char *p = str;
    int cols = 0;

    while (*p) {
        wchar_t wc = L'\0';
        size_t n = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            p++;
            continue;
        }
	
        int w = wcwidth(wc);
        if (w < 0) w = 0;
        if (cols + w > width) break;
        waddnstr(win, p, (int)n);
        cols += w;
        p += n;
    }
    
    for (; cols < width; cols++) waddch(win, ' ');
}

static int text_display_width(const char *str) {
    if (!str) return 0;

    mbstate_t st = {0};
    const char *p = str;
    int cols = 0;

    while (*p) {
        wchar_t wc = L'\0';
        size_t n = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&st, 0, sizeof(st));
            p++;
            cols++;
            continue;
        }

        int w = wcwidth(wc);
        if (w < 0) w = 0;
        cols += w;
        p += n;
    }

    return cols;
}

static void mvwaddstr_slice(WINDOW *win, int y, int x, const char *str,
                            int start_col, int width) {
    if (!win || !str || width <= 0) return;
    if (start_col < 0) start_col = 0;

    wmove(win, y, x);

    mbstate_t st = {0};
    const char *p = str;
    int source_col = 0;
    int drawn_cols = 0;

    while (*p && drawn_cols < width) {
        wchar_t wc = L'\0';
        size_t n = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&st, 0, sizeof(st));
            if (source_col >= start_col && drawn_cols < width) {
                waddch(win, (unsigned char)*p);
                drawn_cols++;
            }
            source_col++;
            p++;
            continue;
        }

        int w = wcwidth(wc);
        if (w < 0) w = 0;

        if (source_col + w <= start_col) {
            source_col += w;
            p += n;
            continue;
        }

        if (source_col < start_col) {
            source_col += w;
            p += n;
            continue;
        }

        if (drawn_cols + w > width) break;

        waddnstr(win, p, (int)n);
        drawn_cols += w;
        source_col += w;
        p += n;
    }

    while (drawn_cols < width) {
        waddch(win, ' ');
        drawn_cols++;
    }
}

void draw_marquee(WINDOW *win, int row, int x, int width,
                         const char *text, CsMarqueeState *state) {
    if (!win || !state || !text || width <= 0) return;

    int total_width = text_display_width(text);
    if (total_width <= width) {
        if (strcmp(state->text, text) != 0 ||
            state->viewport_width != width || state->offset != 0) {
            snprintf(state->text, sizeof(state->text), "%s", text);
            state->viewport_width = width;
            marquee_reset(state);
        }
        mvwaddstr_trunc(win, row, x, text, width);
        return;
    }

    if (strcmp(state->text, text) != 0 || state->viewport_width != width) {
        snprintf(state->text, sizeof(state->text), "%s", text);
        state->viewport_width = width;
        marquee_reset(state);
    }

    int max_offset = total_width - width;
    int64_t now_ms = monotonic_ms();

    if (state->phase == CS_MARQUEE_START_PAUSE) {
        if (now_ms - state->phase_started_ms >= CS_MARQUEE_START_PAUSE_MS) {
            state->phase = CS_MARQUEE_SCROLLING;
            state->last_step_ms = now_ms;
        }
    } else if (state->phase == CS_MARQUEE_SCROLLING) {
        int64_t elapsed = now_ms - state->last_step_ms;
        if (elapsed >= CS_MARQUEE_STEP_MS) {
            int steps = (int)(elapsed / CS_MARQUEE_STEP_MS);
            state->offset += steps;
            state->last_step_ms += (int64_t)steps * CS_MARQUEE_STEP_MS;

            if (state->offset >= max_offset) {
                state->offset = max_offset;
                state->phase = CS_MARQUEE_END_PAUSE;
                state->phase_started_ms = now_ms;
            }
        }
    } else if (now_ms - state->phase_started_ms >= CS_MARQUEE_END_PAUSE_MS) {
        marquee_reset(state);
    }

    mvwaddstr_slice(win, row, x, text, state->offset, width);
}

void mvwaddstr_trunc_highlight(
    WINDOW *win, int y, int x,
    const char *str, int width,
    attr_t base_attr,
    const int *match_pos, const int *match_len, int match_count)
{
    if (width <= 0) return;
    wmove(win, y, x);

    if (match_count == 0 || !match_pos) {
        mvwaddstr_trunc(win, y, x, str, width);
        return;
    }

    mbstate_t st = {0};
    const char *p = str;
    int cols = 0;
    int byte_idx = 0;

    int mi = 0;
    int in_match = 0;

    while (*p) {
        while (mi < match_count && match_pos[mi] + match_len[mi] <= byte_idx) mi++;

        int now_in_match = (mi < match_count &&
                            byte_idx >= match_pos[mi] &&
                            byte_idx <  match_pos[mi] + match_len[mi]);

        if (now_in_match && !in_match) {
            wattron(win, A_BOLD | A_UNDERLINE);
            in_match = 1;
        } else if (!now_in_match && in_match) {
            wattroff(win, A_BOLD | A_UNDERLINE);
            wattron(win, base_attr);
            in_match = 0;
        }

        wchar_t wc = L'\0';
        size_t n = mbrtowc(&wc, p, MB_CUR_MAX, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            p++;
            byte_idx++;
            continue;
        }
	
        int w = wcwidth(wc);
        if (w < 0) w = 0;
        if (cols + w > width) break;
        waddnstr(win, p, (int)n);
        cols += w;
        p += n;
        byte_idx += (int)n;
    }

    if (in_match) {
        wattroff(win, A_BOLD | A_UNDERLINE);
        wattron(win, base_attr);
    }
    
    for (; cols < width; cols++) waddch(win, ' ');
}

void draw_search_input_bar(WINDOW *win, int y, int x, int width,
                           const char *prefix,
                           const char *query, int len, int pos,
                           int *view_start_byte,
                           int show_cursor, int color_pair) {
    if (!win || width <= 0) return;
    if (!prefix) prefix = "";
    if (!query) { query = ""; len = 0; pos = 0; }
    if (len < 0) len = 0;
    if (pos < 0) pos = 0;
    if (pos > len) pos = len;

    wattron(win, COLOR_PAIR(color_pair) | A_BOLD);

    int prefix_cols = text_display_width(prefix);
    if (prefix_cols >= width) {
        mvwaddstr_trunc(win, y, x, prefix, width);
        wattroff(win, COLOR_PAIR(color_pair) | A_BOLD);
        return;
    }

    mvwaddstr_trunc(win, y, x, prefix, prefix_cols);

    int avail = width - prefix_cols - 1;
    if (avail <= 0) {
        if (prefix_cols < width) {
            wmove(win, y, x + prefix_cols);
            waddch(win, ' ');
        }
        wattroff(win, COLOR_PAIR(color_pair) | A_BOLD);
        return;
    }

    int local_vs = view_start_byte ? *view_start_byte : 0;
    if (local_vs < 0 || local_vs > len) local_vs = 0;

    mbstate_t st = {0};
    const char *p = query;
    int cur_disp = 0;
    int byte_pos = 0;
    while (byte_pos < pos && *p) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, p, (size_t)(len - byte_pos), &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&st, 0, sizeof(st));
            p++;
            byte_pos++;
            continue;
        }
        int w = wcwidth(wc);
        if (w < 0) w = 0;
        cur_disp += w;
        p += n;
        byte_pos += (int)n;
    }

    {
        mbstate_t st2 = {0};
        const char *q = query;
        int vs_disp = 0;
        int vb = 0;
        while (vb < local_vs && *q) {
            wchar_t wc;
            size_t n = mbrtowc(&wc, q, (size_t)(len - vb), &st2);
            if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
                memset(&st2, 0, sizeof(st2));
                q++;
                vb++;
                continue;
            }
            int w = wcwidth(wc);
            if (w < 0) w = 0;
            vs_disp += w;
            q += n;
            vb += (int)n;
        }

        if (cur_disp < vs_disp) local_vs = 0;
        if (cur_disp - vs_disp >= avail) {
            int want_vs_disp = cur_disp - (avail - 1);
            local_vs = 0;
            mbstate_t st3 = {0};
            const char *r = query;
            int rb = 0;
            int rd = 0;
            while (*r && rd < want_vs_disp) {
                wchar_t wc;
                size_t n = mbrtowc(&wc, r, (size_t)(len - rb), &st3);
                if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
                    memset(&st3, 0, sizeof(st3));
                    r++;
                    rb++;
                    continue;
                }
                int w = wcwidth(wc);
                if (w < 0) w = 0;
                if (rd + w > want_vs_disp) break;
                rd += w;
                r += n;
                rb += (int)n;
            }
            local_vs = rb;
        }

        if (local_vs > len) local_vs = 0;
    }

    if (view_start_byte) *view_start_byte = local_vs;

    wmove(win, y, x + prefix_cols);
    mbstate_t st2 = {0};
    p = query + local_vs;
    int byte_off = local_vs;
    int rendered_cols = 0;
    int cursor_drawn = 0;

    while (*p && rendered_cols < avail) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, p, (size_t)(len - byte_off), &st2);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&st2, 0, sizeof(st2));
            p++;
            byte_off++;
            continue;
        }
        int w = wcwidth(wc);
        if (w < 0) w = 0;
        if (rendered_cols + w > avail) break;

        int at_cursor = (show_cursor && byte_off == pos && !cursor_drawn);
        if (at_cursor) wattron(win, A_UNDERLINE);

        waddnstr(win, p, (int)n);
        rendered_cols += w;

        if (at_cursor) {
            cursor_drawn = 1;
            wattroff(win, A_UNDERLINE);
        }

        p += n;
        byte_off += (int)n;
    }

    if (show_cursor && !cursor_drawn && rendered_cols < avail) {
        wattron(win, A_UNDERLINE);
        waddch(win, ' ');
        wattroff(win, A_UNDERLINE);
        rendered_cols++;
    }

    for (; rendered_cols < avail + 1; rendered_cols++) waddch(win, ' ');

    wattroff(win, COLOR_PAIR(color_pair) | A_BOLD);
}

static void draw_header(WINDOW *win, int cols) {
    int header_pair = g_search_active ? CP_SEARCH_HEADER : CP_HEADER;

    wattron(win, COLOR_PAIR(header_pair) | A_BOLD);
    mvwhline(win, 0, 0, ' ', cols);

    if (!g_search_active && !g_search_query[0]) {
        char line[CS_SEARCH_MAX + 128];
        snprintf(line, sizeof(line), " clipstar  —  %d items ", g_total_clips);
        mvwaddstr_trunc(win, 0, 0, line, cols);
        wattroff(win, COLOR_PAIR(header_pair) | A_BOLD);
        return;
    }
    wattroff(win, COLOR_PAIR(header_pair) | A_BOLD);

    char prefix[128];
    snprintf(prefix, sizeof(prefix),
             " clipstar  —  %d/%d items  —  Search: ",
             g_nclips, g_total_clips);

    draw_search_input_bar(win, 0, 0, cols, prefix,
                          g_search_query, g_search_len, g_search_pos,
                          &g_search_view_start_byte,
                          g_search_active && g_main_cursor_visible,
                          header_pair);
}

static void draw_list(WINDOW *win, int rows, int cols) {
    int list_rows = rows - 3;
    if (list_rows <= 0) return;

    int max_offset = g_nclips - list_rows;
    if (max_offset < 0) max_offset = 0;

    if (g_cursor < g_offset) g_offset = g_cursor;
    if (g_cursor >= g_offset + list_rows) g_offset = g_cursor - list_rows + 1;

    /* When the terminal grows, the old offset can leave empty space at the
       bottom while there are still items above. Pull the viewport up so the
       list fills the available rows. */
    if (g_offset > max_offset) g_offset = max_offset;
    if (g_offset < 0) g_offset = 0;

    int num_pinned = 0;
    for (int j = 0; j < g_nclips; j++) {
        if (g_clips[j].starred) num_pinned++;
    }

    for (int i = 0; i < list_rows; i++) {
        int idx = g_offset + i;
        int y   = 1 + i;

        if (idx >= g_nclips) {
            wattron(win, COLOR_PAIR(CP_NORMAL));
            mvwhline(win, y, 0, ' ', cols);
            wattroff(win, COLOR_PAIR(CP_NORMAL));
            continue;
        }

        Clip *c = &g_clips[idx];
        int hide_search_cursor = (g_search_active && g_search_query[0] == '\0');
        int selected = g_main_cursor_visible &&
                       (idx == g_cursor) && !hide_search_cursor;
        int is_sel   = c->selected;
        int is_current = (c->id == g_newest_clip_id);

        if (selected)
            wattron(win, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else
            wattron(win, COLOR_PAIR(CP_NORMAL));

        mvwhline(win, y, 0, ' ', cols);

        if (is_current) {
            if (selected) {
                wattron(win, COLOR_PAIR(CP_CURRENT_SEL) | A_BOLD);
                mvwprintw(win, y, 0, "◉");
                wattroff(win, COLOR_PAIR(CP_CURRENT_SEL) | A_BOLD);
                wattron(win, COLOR_PAIR(CP_SELECTED) | A_BOLD);
            } else {
                wattron(win, COLOR_PAIR(CP_CURRENT) | A_BOLD);
                mvwprintw(win, y, 0, "◉");
                wattroff(win, COLOR_PAIR(CP_CURRENT) | A_BOLD);
                wattron(win, COLOR_PAIR(CP_NORMAL));
            }
        }

        if (c->starred) {
            mvwprintw(win, y, 1, "%c %s", is_sel ? '*' : ' ', " ▶ ");
        } else {
            mvwprintw(win, y, 1, "%c%3d", is_sel ? '*' : ' ', (idx - num_pinned) + 1);
        }

        if (selected) wattroff(win, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else          wattroff(win, COLOR_PAIR(CP_NORMAL));

        int label_color = display_color_for_clip(c);
        const char *label = display_label_for_clip(c);
        wattron(win, COLOR_PAIR(label_color) | (selected ? A_BOLD : 0));
        mvwprintw(win, y, 6, " %s ", label);
        wattroff(win, COLOR_PAIR(label_color) | A_BOLD);

        if (selected) wattron(win, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else          wattron(win, COLOR_PAIR(CP_NORMAL));

        char ts_buf[32];
        fmt_ts(c->timestamp, ts_buf, sizeof(ts_buf));
        mvwprintw(win, y, 15, "%s", ts_buf);

        mvwaddch(win, y, 31, ' ');

        int preview_x    = 33;
        int preview_cols = cols - preview_x - 1;
        if (preview_cols > 0) {
            if (c->type == CS_TYPE_IMAGE) {
                char img_label[512];
                snprintf(img_label, sizeof(img_label), "%s  [%s]", 
                         (c->preview && c->preview[0]) ? c->preview : "Copied image",
                         c->mime_type[0] ? c->mime_type : "binary");

                if (g_search_query[0] && c->match_count > 0) {
                    attr_t base = (attr_t)(selected
                        ? (COLOR_PAIR(CP_SELECTED) | A_BOLD)
                        : COLOR_PAIR(CP_NORMAL));
                    mvwaddstr_trunc_highlight(
                        win, y, preview_x, img_label, preview_cols,
                        base,
                        c->match_pos, c->match_len, c->match_count);
                } else {
                    mvwaddstr_trunc(win, y, preview_x, img_label, preview_cols);
                }
            } else {
                if (g_search_query[0] && c->match_count > 0) {
                    attr_t base = (attr_t)(selected
                        ? (COLOR_PAIR(CP_SELECTED) | A_BOLD)
                        : COLOR_PAIR(CP_NORMAL));
                    mvwaddstr_trunc_highlight(
                        win, y, preview_x, c->preview, preview_cols,
                        base,
                        c->match_pos, c->match_len, c->match_count);
                } else {
                    mvwaddstr_trunc(win, y, preview_x, c->preview, preview_cols);
                }
            }
        }

        if (selected) wattroff(win, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else          wattroff(win, COLOR_PAIR(CP_NORMAL));
    }
}

static void draw_preview(WINDOW *win, int row, int cols) {
    wattron(win, COLOR_PAIR(CP_BORDER));
    mvwhline(win, row, 0, ACS_HLINE, cols);
    wattroff(win, COLOR_PAIR(CP_BORDER));

    int detail_index = main_detail_index();
    if (detail_index < 0 || detail_index >= g_nclips) return;

    Clip *c = &g_clips[detail_index];

    wattron(win, COLOR_PAIR(CP_DIM));
    mvwprintw(win, row, 2, " ID:%" PRId64 " | %s | %s ",
              c->id, display_label_for_clip(c),
              (c->mime_type && c->mime_type[0]) ? c->mime_type : "—");
    wattroff(win, COLOR_PAIR(CP_DIM));
}

static int draw_right_text(WINDOW *win, int row, int cols, const char *text,
                           int color_pair, attr_t attrs) {
    if (!win || !text || !text[0] || cols <= 0) return 0;

    int full_width = text_display_width(text);
    int draw_width = full_width > cols ? cols : full_width;
    int x = cols - draw_width;
    if (x < 0) x = 0;

    wattron(win, attrs | COLOR_PAIR(color_pair));
    mvwaddstr_trunc(win, row, x, text, draw_width);
    wattroff(win, attrs | COLOR_PAIR(color_pair));
    return draw_width;
}

int draw_message_right(WINDOW *win, int row, int cols,
                              int max_width, const char *msg) {
    if (!msg || !msg[0] || cols <= 0 || max_width <= 0) return 0;

    while (*msg == ' ' || *msg == '\t') msg++;

    char clean[256];
    snprintf(clean, sizeof(clean), "%s", msg);

    size_t clean_len = strlen(clean);
    while (clean_len > 0 &&
           (clean[clean_len - 1] == ' ' || clean[clean_len - 1] == '\t')) {
        clean[--clean_len] = '\0';
    }

    if (clean[0] == '\0') return 0;

    char buf[256];
    snprintf(buf, sizeof(buf), " %s ", clean);

    int full_width = text_display_width(buf);
    int draw_width = full_width;
    if (draw_width > max_width) draw_width = max_width;
    if (draw_width > cols) draw_width = cols;
    if (draw_width <= 0) return 0;

    int x = cols - draw_width;
    if (x < 0) x = 0;

    wattron(win, COLOR_PAIR(CP_FOOTER_ERROR) | A_BOLD);
    mvwaddstr_trunc(win, row, x, buf, draw_width);
    wattroff(win, COLOR_PAIR(CP_FOOTER_ERROR) | A_BOLD);
    return draw_width;
}

int footer_message_max_width(int available_width) {
    if (available_width <= 1) return 0;

    int shortcut_reserve;
    if (available_width >= 72)
        shortcut_reserve = 36;
    else
        shortcut_reserve = available_width / 2;

    if (shortcut_reserve < 12)
        shortcut_reserve = available_width < 12 ? available_width : 12;

    int max_width = available_width - shortcut_reserve;
    if (max_width > 0) max_width--; /* visual gap between shortcuts/message */
    return max_width > 0 ? max_width : 0;
}

int draw_selection_count_right(WINDOW *win, int row, int cols, int count) {
    if (!win || count <= 0 || cols <= 0) return 0;

    char buf[64];
    snprintf(buf, sizeof(buf), " [%d items selected] ", count);
    return draw_right_text(win, row, cols, buf, CP_FOOTER_SELECTION, A_BOLD);
}

static int format_expiry_text(char *buf, size_t buf_size, int64_t expires_at) {
    if (!buf || buf_size == 0 || expires_at <= 0) return 0;

    int64_t remaining = expires_at - (int64_t)time(NULL);

    if (remaining <= 0) {
        snprintf(buf, buf_size, " Expired — removing... ");
    } else {
        int64_t days = remaining / 86400;
        int64_t hours = (remaining % 86400) / 3600;
        int64_t minutes = (remaining % 3600) / 60;
        int64_t seconds = remaining % 60;

        if (days > 0) {
            snprintf(buf, buf_size,
                     " Expires in %" PRId64 "d %02" PRId64 "h %02" PRId64 "m ",
                     days, hours, minutes);
        } else if (hours > 0) {
            snprintf(buf, buf_size,
                     " Expires in %" PRId64 "h %02" PRId64 "m ",
                     hours, minutes);
        } else if (minutes > 0) {
            snprintf(buf, buf_size,
                     " Expires in %" PRId64 "m %02" PRId64 "s ",
                     minutes, seconds);
        } else {
            snprintf(buf, buf_size,
                     " Expires in %" PRId64 "s ", seconds);
        }
    }

    return text_display_width(buf);
}

int draw_expiry_right(WINDOW *win, int row, int cols,
                             int64_t expires_at) {
    char buf[96] = {0};
    if (!format_expiry_text(buf, sizeof(buf), expires_at)) return 0;
    return draw_right_text(win, row, cols, buf, CP_FOOTER_EXPIRY, A_BOLD);
}

int draw_position_right(WINDOW *win, int row, int cols,
                               int cursor, int count) {
    if (!win || count <= 0 || cursor < 0 || cols <= 0) return 0;

    char buf[48];
    snprintf(buf, sizeof(buf), " %d/%d ", cursor + 1, count);
    return draw_right_text(win, row, cols, buf, CP_STATUS, A_NORMAL);
}

static const char *main_footer_shortcuts(void) {
    if (g_search_active) {
        return " ↑↓ Navigate  Enter Copy  Space Open  Del Delete  C-? Help  Esc Clear ";
    }

    return " ↑↓ Navigate  Enter Copy  Space Open  Del Delete  C-? Help  Esc Quit ";
}

const char *multi_footer_shortcuts(int is_url_list, int search_active) {
    (void)is_url_list;
    if (search_active) {
        return " ↑↓ Navigate  Enter Copy  Del Delete  C-? Help  Esc Clear ";
    }
    return " ↑↓ Navigate  Enter Copy  Space Open  Del Delete  / Search  C-? Help  Esc Close ";
}

static void draw_status(WINDOW *win, int row, int cols) {
    int64_t now_ms = monotonic_ms();

    /* The footer itself is always light gray. Messages, selection counters,
       and expiry text paint only the cells occupied by their own content. */
    wattron(win, COLOR_PAIR(CP_STATUS));
    mvwhline(win, row, 0, ' ', cols);
    wattroff(win, COLOR_PAIR(CP_STATUS));

    int right_width = 0;
    int selected_count = sel_count();
    int expiry_index = main_expiry_index(now_ms);
    int status_visible = g_status_msg[0] &&
                         now_ms < g_status_msg_time + 3000;

    if (status_visible) {
        marquee_note_activity(&g_footer_marquee);
        right_width = draw_message_right(win, row, cols,
                                         footer_message_max_width(cols),
                                         g_status_msg);
    } else {
        /* Selection feedback owns the footer completely. Expiry uses a
           separate timer and restarts only after selection has ended. */
        if (selected_count > 0) {
            right_width = draw_selection_count_right(win, row, cols,
                                                      selected_count);
        } else if (expiry_index >= 0 && expiry_index < g_nclips &&
                   g_clips[expiry_index].generated &&
                   g_clips[expiry_index].expires_at > 0) {
            right_width = draw_expiry_right(win, row, cols,
                                            g_clips[expiry_index].expires_at);
        } else if (g_nclips > 0) {
            right_width = draw_position_right(win, row, cols,
                                              g_cursor, g_nclips);
        }
    }

    int shortcut_width = cols - right_width;
    if (right_width > 0 && shortcut_width > 0) shortcut_width--;
    if (shortcut_width < 0) shortcut_width = 0;

    /* Right-hand content temporarily switches color pairs. Re-apply the
       footer pair before drawing the shortcuts so they always remain visible
       on the light-gray portion of the row. */
    wattron(win, COLOR_PAIR(CP_STATUS));
    draw_marquee(win, row, 0, shortcut_width,
                  main_footer_shortcuts(), &g_footer_marquee);
    wattroff(win, COLOR_PAIR(CP_STATUS));
}

void redraw_deferred(WINDOW *win) {
    int rows, cols;
    getmaxyx(win, rows, cols);

    werase(win);
    draw_header(win, cols);
    draw_list(win, rows, cols);
    draw_preview(win, rows - 2, cols);
    draw_status(win, rows - 1, cols);
    wnoutrefresh(win);
}

void redraw(WINDOW *win) {
    redraw_deferred(win);
    doupdate();
}

static int dialog_confirm_geometry(int *out_h, int *out_w,
                                   int *out_y, int *out_x) {
    int dlg_h = 7;
    int dlg_w = 54;

    if (LINES < dlg_h) dlg_h = LINES;
    if (COLS > 0 && dlg_w > COLS - 4) dlg_w = COLS - 4;
    if (dlg_w < 32) dlg_w = COLS > 4 ? COLS - 2 : COLS;

    /* Seven rows are required by this confirmation layout. Refuse to create
       a partially-addressable ncurses window while the terminal is too small;
       a following KEY_RESIZE can make it usable again in callers that own a
       larger modal, while a standalone confirmation safely resolves to NO. */
    if (dlg_h < 7 || dlg_w < 16) return 0;

    int dy = (LINES - dlg_h) / 2;
    int dx = (COLS  - dlg_w) / 2;
    if (dy < 0) dy = 0;
    if (dx < 0) dx = 0;

    if (out_h) *out_h = dlg_h;
    if (out_w) *out_w = dlg_w;
    if (out_y) *out_y = dy;
    if (out_x) *out_x = dx;
    return 1;
}

static WINDOW *dialog_confirm_create_window(int *out_h, int *out_w) {
    int dlg_h = 0, dlg_w = 0, dy = 0, dx = 0;
    if (!dialog_confirm_geometry(&dlg_h, &dlg_w, &dy, &dx))
        return NULL;

    WINDOW *dlg = newwin(dlg_h, dlg_w, dy, dx);
    if (!dlg) return NULL;

    keypad(dlg, TRUE);
    nodelay(dlg, FALSE);
    clearok(dlg, TRUE);

    if (out_h) *out_h = dlg_h;
    if (out_w) *out_w = dlg_w;
    return dlg;
}

static void dialog_confirm_draw(WINDOW *dlg, int dlg_h, int dlg_w,
                                const char *title,
                                const char *line1, const char *line2,
                                int focus) {
    werase(dlg);

    wattron(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);
    box(dlg, 0, 0);
    int title_len = (int)strlen(title);
    int title_x = (dlg_w - title_len - 2) / 2;
    if (title_x < 1) title_x = 1;
    if (title_len + 2 < dlg_w - 1)
        mvwprintw(dlg, 0, title_x, " %s ", title);
    else
        mvwaddstr_trunc(dlg, 0, 2, title, dlg_w - 4);
    wattroff(dlg, COLOR_PAIR(CP_HEADER) | A_BOLD);

    int text_cols = dlg_w - 6;
    wattron(dlg, COLOR_PAIR(CP_NORMAL));
    mvwaddstr_trunc(dlg, 2, 3, line1, text_cols);
    mvwaddstr_trunc(dlg, 3, 3, line2, text_cols);
    wattroff(dlg, COLOR_PAIR(CP_NORMAL));

    int btn_x = (dlg_w - 22) / 2;
    if (btn_x < 2) btn_x = 2;

    if (focus == 0) wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
    else            wattron(dlg, COLOR_PAIR(CP_DIM));
    mvwprintw(dlg, dlg_h - 2, btn_x, "[ y ] YES");
    if (focus == 0) wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
    else            wattroff(dlg, COLOR_PAIR(CP_DIM));

    if (btn_x + 13 < dlg_w - 2) {
        if (focus == 1) wattron(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else            wattron(dlg, COLOR_PAIR(CP_DIM));
        mvwprintw(dlg, dlg_h - 2, btn_x + 13, "[ n ] NO");
        if (focus == 1) wattroff(dlg, COLOR_PAIR(CP_SELECTED) | A_BOLD);
        else            wattroff(dlg, COLOR_PAIR(CP_DIM));
    }
}

static int dialog_confirm_core(const char *title, const char *line1,
                               const char *line2, int default_focus,
                               int restore_stdscr,
                               CsDialogResizeHandler resize_handler,
                               void *resize_userdata) {
    int dlg_h = 0, dlg_w = 0;
    WINDOW *dlg = dialog_confirm_create_window(&dlg_h, &dlg_w);
    if (!dlg) return 0;

    int focus = default_focus ? 1 : 0;
    int result = 0;
    int wait_for_input = 1;

    while (wait_for_input) {
        dialog_confirm_draw(dlg, dlg_h, dlg_w,
                            title, line1, line2, focus);
        wrefresh(dlg);

        int ch = wgetch(dlg);
        switch (ch) {
            case KEY_RESIZE: {
                /* KEY_RESIZE belongs to the whole modal stack, not just this
                   topmost window. Let an embedded owner rebuild its geometry
                   first; standalone confirmations rebuild stdscr themselves. */
                int owner_ok = 1;
                if (resize_handler) {
                    owner_ok = resize_handler(resize_userdata);
                } else {
                    clearok(stdscr, TRUE);
                    touchwin(stdscr);
                    redraw_deferred(stdscr);
                }

                delwin(dlg);
                dlg = NULL;
                if (!owner_ok) {
                    wait_for_input = 0;
                    result = 0;
                    break;
                }

                dlg = dialog_confirm_create_window(&dlg_h, &dlg_w);
                if (!dlg) {
                    wait_for_input = 0;
                    result = 0;
                    break;
                }
                break;
            }

            case KEY_LEFT:
            case KEY_RIGHT:
            case KEY_UP:
            case KEY_DOWN:
            case '\t':
                focus = 1 - focus;
                break;

            case 'y':
            case 'Y':
                result = 1;
                wait_for_input = 0;
                break;

            case 'n':
            case 'N':
            case 27:
                result = 0;
                wait_for_input = 0;
                break;

            case '\n':
            case '\r':
            case KEY_ENTER:
                result = (focus == 0) ? 1 : 0;
                wait_for_input = 0;
                break;

            default:
                break;
        }
    }

    if (dlg) delwin(dlg);

    if (restore_stdscr) {
        clearok(stdscr, FALSE);
        touchwin(stdscr);
        redraw(stdscr);
    }

    return result;
}

static int dialog_confirm(const char *title, const char *line1,
                          const char *line2, int default_focus) {
    return dialog_confirm_core(title, line1, line2, default_focus,
                               1, NULL, NULL);
}

int dialog_confirm_embedded(const char *title, const char *line1,
                            const char *line2, int default_focus,
                            CsDialogResizeHandler resize_handler,
                            void *resize_userdata) {
    return dialog_confirm_core(title, line1, line2, default_focus,
                               0, resize_handler, resize_userdata);
}

static const char *const cs_help_main_lines[] = {
    "Navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move the cursor",
    "  PgUp / PgDn                  Move one page",
    "  Home / End                   First or last item",
    "",
    "Selection",
    "  Shift-Up / Shift-Down        Extend selection",
    "  Shift-Home / Shift-End       Select to first or last",
    "  Ctrl-click                   Toggle one item",
    "  Esc                          Clear selection",
    "",
    "Actions",
    "  Enter                        Copy item or selection",
    "  Space                        Open selected items / edit one TEXT",
    "  Delete                       Delete item or selection",
    "  Shift-Delete                 Delete all unpinned items",
    "  Ctrl-O                       Pin or unpin item",
    "  Ctrl-G                       Generate paste or short URL",
    "  Ctrl-R                       QR: one TEXT/URL or multiple TEXT",
    "  F5 or r                      Reload history",
    "  /                            Start search",
    "  a                            About clipstar",
    "  Ctrl-?                       Open help for normal mode",
    "  Esc or q                     Quit"
};

static const char *const cs_help_search_lines[] = {
    "Result navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move through results",
    "  PgUp / PgDn                  Move one result page",
    "  Shift-Up / Shift-Down        Extend result selection",
    "  Shift-Home / Shift-End       Select to first or last result",
    "  Ctrl-click                   Toggle one result",
    "",
    "Query filters",
    "  url:<query>                  Search URLs only (URLs excluded by default)",
    "  term1 term2                  Match all terms in any order",
    "",
    "Query editing",
    "  Left / Right, Ctrl-B / Ctrl-F  Move insertion cursor",
    "  Home / End, Ctrl-A / Ctrl-E    Start or end of query",
    "  Alt-B / Alt-F                  Move by word",
    "  Backspace / Ctrl-H              Delete previous character",
    "  Ctrl-D                           Delete next character",
    "  Ctrl-W / Alt-Backspace          Delete previous word",
    "  Alt-D                            Delete next word",
    "  Ctrl-K / Ctrl-U                  Delete to end or start",
    "  Ctrl-Y                           Restore killed text",
    "  Ctrl-T                           Transpose characters",
    "",
    "Result actions",
    "  Enter                        Copy result or selection",
    "  Space                        Open selected results / edit one TEXT",
    "  Delete                       Delete result or selection",
    "  Ctrl-O                       Pin or unpin result",
    "  Ctrl-G                       Generate paste or short URL",
    "  Ctrl-R                       QR: one TEXT/URL or multiple TEXT",
    "  Ctrl-?                       Open help for search mode",
    "  Esc                          Clear search and return"
};

static const char *const cs_help_multi_url_lines[] = {
    "URL MULTI navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move the cursor",
    "  PgUp / PgDn                  Move one page",
    "  Home / End                   First or last URL",
    "",
    "Selection",
    "  Shift-Up / Shift-Down        Extend selection",
    "  Shift-Home / Shift-End       Select to first or last",
    "  Ctrl-click                   Toggle one URL",
    "  Esc                          Clear selection",
    "",
    "Actions",
    "  Enter                        Copy URL or selection",
    "  Space                        Open URL or selection",
    "  Delete                       Remove URL or selection",
    "  /                            Start search (url: pre-filled)",
    "  Ctrl-G                       Shorten URL under cursor",
    "  Ctrl-R                       Generate QR for URL under cursor",
    "  Ctrl-?                       Open help for URL MULTI mode",
    "  Esc                          Close the MULTI window"
};

static const char *const cs_help_multi_file_lines[] = {
    "FILE/FOLDER MULTI navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move the cursor",
    "  PgUp / PgDn                  Move one page",
    "  Home / End                   First or last item",
    "",
    "Selection",
    "  Shift-Up / Shift-Down        Extend selection",
    "  Shift-Home / Shift-End       Select to first or last",
    "  Ctrl-click                   Toggle one item",
    "  Esc                          Clear selection",
    "",
    "Actions",
    "  Enter                        Copy item or selection",
    "  Space                        Open item or selection",
    "  Delete                       Remove item or selection",
    "  /                            Start search",
    "  Ctrl-?                       Open help for FILE/FOLDER MULTI mode",
    "  Esc                          Close the MULTI window"
};

static const char *const cs_help_multi_url_search_lines[] = {
    "Result navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move through results",
    "  PgUp / PgDn                  Move one result page",
    "  Home / End                   First or last result",
    "  Shift-Up / Shift-Down        Extend result selection",
    "  Shift-Home / Shift-End       Select to first or last result",
    "  Ctrl-click                   Toggle one result",
    "",
    "Query filters",
    "  url:<query>                  Pre-filled by default for URL search",
    "  term1 term2                  Match all terms in any order",
    "",
    "Query editing",
    "  Left / Right, Ctrl-B / Ctrl-F  Move insertion cursor",
    "  Ctrl-A / Ctrl-E                Start or end of query",
    "  Alt-B / Alt-F                  Move by word",
    "  Backspace / Ctrl-H             Delete previous character",
    "  Ctrl-D                         Delete next character",
    "  Ctrl-W / Alt-Backspace         Delete previous word",
    "  Alt-D                          Delete next word",
    "  Ctrl-K / Ctrl-U                Delete to end or start",
    "  Ctrl-Y                         Restore killed text",
    "  Ctrl-T                         Transpose characters",
    "",
    "Result actions",
    "  Enter                        Copy URL or selection",
    "  Delete                       Remove URL or selection",
    "  Ctrl-G                       Shorten URL under cursor",
    "  Ctrl-R                       Generate QR for URL under cursor",
    "  Ctrl-?                       Open help for URL MULTI search",
    "  Esc                          Clear selection or exit search"
};

static const char *const cs_help_multi_file_search_lines[] = {
    "Result navigation",
    "  Up / Down, Ctrl-P / Ctrl-N   Move through results",
    "  PgUp / PgDn                  Move one result page",
    "  Home / End                   First or last result",
    "  Shift-Up / Shift-Down        Extend result selection",
    "  Shift-Home / Shift-End       Select to first or last result",
    "  Ctrl-click                   Toggle one result",
    "",
    "Query filters",
    "  term1 term2                  Match all terms in any order",
    "",
    "Query editing",
    "  Left / Right, Ctrl-B / Ctrl-F  Move insertion cursor",
    "  Ctrl-A / Ctrl-E                Start or end of query",
    "  Alt-B / Alt-F                  Move by word",
    "  Backspace / Ctrl-H             Delete previous character",
    "  Ctrl-D                         Delete next character",
    "  Ctrl-W / Alt-Backspace         Delete previous word",
    "  Alt-D                          Delete next word",
    "  Ctrl-K / Ctrl-U                Delete to end or start",
    "  Ctrl-Y                         Restore killed text",
    "  Ctrl-T                         Transpose characters",
    "",
    "Result actions",
    "  Enter                        Copy item or selection",
    "  Delete                       Remove item or selection",
    "  Ctrl-?                       Open help for FILE/FOLDER MULTI search",
    "  Esc                          Clear selection or exit search"
};

static CsHelpResult dialog_show_text_modal(const char *title,
                                           const char *const *lines,
                                           int line_count,
                                           const char *footer_text,
                                           int close_key,
                                           int close_key_alt,
                                           int *saved_offset) {
    int offset = saved_offset ? *saved_offset : 0;
    CsHelpResult result = CS_HELP_RESULT_CLOSED;
    WINDOW *modal = NULL;

    for (;;) {
        int max_line_width = text_display_width(title) + 4;
        for (int i = 0; i < line_count; i++) {
            int w = text_display_width(lines[i]) + 4;
            if (w > max_line_width) max_line_width = w;
        }
        if (footer_text) {
            int fw = text_display_width(footer_text) + 4;
            if (fw > max_line_width) max_line_width = fw;
        }

        int dlg_w = max_line_width;
        if (dlg_w < 48) dlg_w = 48;
        if (dlg_w > 82) dlg_w = 82;
        if (dlg_w > COLS - 4) dlg_w = COLS - 4;
        if (dlg_w < 24) dlg_w = COLS > 2 ? COLS - 2 : COLS;

        int wanted_h = line_count + 4;
        int dlg_h = wanted_h;
        if (dlg_h > LINES - 4) dlg_h = LINES - 4;
        if (dlg_h < 8) dlg_h = LINES > 2 ? LINES - 2 : LINES;

        if (dlg_w < 16 || dlg_h < 6) break;

        int dy = (LINES - dlg_h) / 2;
        int dx = (COLS - dlg_w) / 2;
        if (dy < 0) dy = 0;
        if (dx < 0) dx = 0;

        modal = newwin(dlg_h, dlg_w, dy, dx);
        if (!modal) break;

        keypad(modal, TRUE);
        wtimeout(modal, -1);

        int content_rows = dlg_h - 3;
        if (content_rows < 1) content_rows = 1;
        int max_offset = line_count - content_rows;
        if (max_offset < 0) max_offset = 0;
        if (offset > max_offset) offset = max_offset;
        if (offset < 0) offset = 0;

        werase(modal);
        wattron(modal, COLOR_PAIR(CP_HEADER) | A_BOLD);
        box(modal, 0, 0);
        char title_buf[128];
        snprintf(title_buf, sizeof(title_buf), " %s ", title);
        mvwaddstr_trunc(modal, 0, 2, title_buf, dlg_w - 4);
        wattroff(modal, COLOR_PAIR(CP_HEADER) | A_BOLD);

        for (int row = 0; row < content_rows; row++) {
            int idx = offset + row;
            int y = 1 + row;
            mvwhline(modal, y, 1, ' ', dlg_w - 2);
            if (idx >= line_count) continue;

            const char *line = lines[idx];
            int category = line[0] != '\0' && line[0] != ' ';
            if (category)
                wattron(modal, COLOR_PAIR(CP_TYPE_URL) | A_BOLD);
            else
                wattron(modal, COLOR_PAIR(CP_NORMAL));

            mvwaddstr_trunc(modal, y, 2, line, dlg_w - 4);

            if (category)
                wattroff(modal, COLOR_PAIR(CP_TYPE_URL) | A_BOLD);
            else
                wattroff(modal, COLOR_PAIR(CP_NORMAL));
        }

        wattron(modal, COLOR_PAIR(CP_STATUS));
        mvwhline(modal, dlg_h - 2, 1, ' ', dlg_w - 2);
        mvwaddstr_trunc(modal, dlg_h - 2, 2,
                        footer_text ? footer_text : " Esc Close ",
                        dlg_w - 4);
        if (line_count > content_rows)
            draw_position_right(modal, dlg_h - 2, dlg_w - 1,
                                offset, max_offset + 1);
        wattroff(modal, COLOR_PAIR(CP_STATUS));

        wrefresh(modal);
        int ch = wgetch(modal);

        if (ch == KEY_RESIZE) {
            /* The modal does not own the geometry or contents of the
               window below it. Return the resize event to that caller so
               it can rebuild its complete layer before reopening. */
            result = CS_HELP_RESULT_RESIZE;
            delwin(modal);
            modal = NULL;
            if (saved_offset) *saved_offset = offset;
            return result;
        }

        if ((close_key >= 0 && ch == close_key) ||
            (close_key_alt >= 0 && ch == close_key_alt) ||
            ch == 'q' || ch == 'Q' || ch == 27 ||
            ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            delwin(modal);
            modal = NULL;
            if (saved_offset) *saved_offset = offset;
            return result;
        }

        switch (ch) {
            case KEY_UP:
            case 'k':
                if (offset > 0) offset--;
                break;
            case KEY_DOWN:
            case 'j':
                if (offset < max_offset) offset++;
                break;
            case KEY_PPAGE:
                offset -= content_rows;
                if (offset < 0) offset = 0;
                break;
            case KEY_NPAGE:
                offset += content_rows;
                if (offset > max_offset) offset = max_offset;
                break;
            case KEY_HOME:
                offset = 0;
                break;
            case KEY_END:
                offset = max_offset;
                break;
            default:
                break;
        }

        delwin(modal);
        modal = NULL;
    }

    if (modal) delwin(modal);
    if (saved_offset) *saved_offset = offset;
    return result;
}

CsHelpResult dialog_show_help(CsHelpContext context, int *saved_offset) {
    const char *const *lines = cs_help_main_lines;
    int line_count = (int)(sizeof(cs_help_main_lines) /
                           sizeof(cs_help_main_lines[0]));
    const char *title = "clipstar normal shortcuts";

    if (context == CS_HELP_SEARCH) {
        lines = cs_help_search_lines;
        line_count = (int)(sizeof(cs_help_search_lines) /
                           sizeof(cs_help_search_lines[0]));
        title = "clipstar search shortcuts";
    } else if (context == CS_HELP_MULTI_URL) {
        lines = cs_help_multi_url_lines;
        line_count = (int)(sizeof(cs_help_multi_url_lines) /
                           sizeof(cs_help_multi_url_lines[0]));
        title = "clipstar URL MULTI shortcuts";
    } else if (context == CS_HELP_MULTI_FILES) {
        lines = cs_help_multi_file_lines;
        line_count = (int)(sizeof(cs_help_multi_file_lines) /
                           sizeof(cs_help_multi_file_lines[0]));
        title = "clipstar FILE/FOLDER MULTI shortcuts";
    } else if (context == CS_HELP_MULTI_URL_SEARCH) {
        lines = cs_help_multi_url_search_lines;
        line_count = (int)(sizeof(cs_help_multi_url_search_lines) /
                           sizeof(cs_help_multi_url_search_lines[0]));
        title = "clipstar URL MULTI search shortcuts";
    } else if (context == CS_HELP_MULTI_FILES_SEARCH) {
        lines = cs_help_multi_file_search_lines;
        line_count = (int)(sizeof(cs_help_multi_file_search_lines) /
                           sizeof(cs_help_multi_file_search_lines[0]));
        title = "clipstar FILE/FOLDER MULTI search shortcuts";
    }

    return dialog_show_text_modal(
        title, lines, line_count,
        " ↑↓ Scroll  PgUp/PgDn Page  C-?/Esc Close ",
        CS_KEY_HELP, -1, saved_offset);
}

CsHelpResult dialog_show_about(int *saved_offset) {
    char version_line[128];
    char items_line[128];
    char db_line[1152];
    int pinned = db_count_pinned_clips();

    snprintf(version_line, sizeof(version_line),
             "  Version:      %s", CLIPSTAR_VERSION);
    snprintf(items_line, sizeof(items_line),
             "  History:      %d stored items (%d/5 pinned, max %d)",
             g_total_clips, pinned, CS_MAX_HISTORY);
    snprintf(db_line, sizeof(db_line),
             "  Database:     %s", g_db_path[0] ? g_db_path : "(unknown)");

    const char *lines[] = {
        "clipstar",
        "  Fast, keyboard-driven clipboard history manager",
        "  for X11 and Wayland (via XWayland).",
        "",
        "Application",
        "  Name:         clipstar",
        version_line,
        "  Creator:      Ronan Neto <ronannetox@gmail.com>",
        "  Copyright:    Copyright (C) 2026 Ronan Neto",
        "  License:      GNU GPL v3.0 or later",
        "  Repository:   https://github.com/ronannetox/clipstar",
        "",
        "Runtime",
        "  Interface:    ncurses TUI + SQLite WAL daemon",
        items_line,
        db_line
    };

    int line_count = (int)(sizeof(lines) / sizeof(lines[0]));
    return dialog_show_text_modal(
        "About clipstar", lines, line_count,
        " ↑↓ Scroll  a/Esc/Enter Close ",
        CS_KEY_ABOUT, 'A', saved_offset);
}

static int confirm_delete(void) {
    if (g_nclips == 0) return 0;

    Clip *c = &g_clips[g_cursor];
    char line1[64];
    char line2[CS_PREVIEW_LEN + 32];

    snprintf(line1, sizeof(line1), "Delete item #%d?", g_cursor + 1);

    const char *preview = c->preview;
    if (c->type == CS_TYPE_IMAGE) {
        preview = "[image]";
    } else if (!preview || preview[0] == '\0') {
        preview = "[empty]";
    }

    snprintf(line2, sizeof(line2), "Content: %s", preview);

    return dialog_confirm("Confirm deletion", line1, line2, 0);
}

int confirm_delete_all(void) {
    int normal_count = count_unpinned_clips();
    if (normal_count == 0) {
        set_status_msg(" No normal items to delete. Unpin items first. ");
        return 0;
    }

    char line1[64], line2[64];
    snprintf(line1, sizeof(line1), "Delete all %d normal items?", normal_count);
    snprintf(line2, sizeof(line2), "Pinned items will be kept.");
    return dialog_confirm("!  DELETE NORMAL ITEMS  !", line1, line2, 1);
}

void init_colors(void) {
    if (!has_colors()) return;
    start_color();
    use_default_colors();

    short footer_fg = COLOR_BLACK;
    short footer_bg = COLOR_WHITE;

    /* Use a real neutral gray on 256-color terminals. COLOR_WHITE remains
       the portable light-gray fallback on terminals with a smaller palette. */
    if (COLORS >= 256) {
        footer_fg = 16;
        footer_bg = 252; /* light gray */
    }

    init_pair(CP_NORMAL,    -1,              -1);
    init_pair(CP_SELECTED,  footer_fg,       footer_bg);
    init_pair(CP_HEADER,    COLOR_WHITE,     COLOR_BLUE);
    init_pair(CP_STATUS,    footer_fg,       footer_bg);
    init_pair(CP_TYPE_TXT,  COLOR_GREEN,     -1);
    init_pair(CP_TYPE_IMG,  COLOR_MAGENTA,   -1);
    init_pair(CP_TYPE_FILE, COLOR_YELLOW,    -1);
    init_pair(CP_TYPE_FOLDER, COLOR_BLUE,    -1);
    init_pair(CP_TYPE_URL,  COLOR_CYAN,      -1);
    init_pair(CP_TYPE_MULTI, COLOR_WHITE,   COLOR_MAGENTA);
    init_pair(CP_BORDER,    COLOR_CYAN,      -1);
    init_pair(CP_DIM,       COLOR_WHITE,     -1);
    init_pair(CP_ERROR,     COLOR_RED,       COLOR_BLACK);
    init_pair(CP_CURRENT,   COLOR_RED,       -1);
    init_pair(CP_CURRENT_SEL, COLOR_RED,     footer_bg);
    init_pair(CP_SELECTION_MSG, COLOR_GREEN,   COLOR_BLACK);
    init_pair(CP_SEARCH_HEADER, footer_fg,       footer_bg);
    init_pair(CP_EXPIRY,        COLOR_YELLOW,   COLOR_BLACK);
    init_pair(CP_FOOTER_ERROR,     COLOR_RED,    COLOR_BLACK);
    init_pair(CP_FOOTER_SELECTION, COLOR_GREEN,  COLOR_BLACK);
    init_pair(CP_FOOTER_EXPIRY,    COLOR_YELLOW, COLOR_BLACK);
}

static int sq_prev_cp_buf(const char *buf, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)buf[pos] & 0xC0) == 0x80)
        pos--;
    return pos;
}

static int sq_next_cp_buf(const char *buf, int len, int pos) {
    if (pos >= len) return len;
    mbstate_t st = {0};
    size_t n = mbrtowc(NULL, buf + pos, (size_t)(len - pos), &st);
    if (n == (size_t)-1 || n == (size_t)-2 || n == 0)
        n = 1;
    pos += (int)n;
    if (pos > len) pos = len;
    return pos;
}

static int sq_is_word_sep(unsigned char c) {
    if (c <= ' ') return 1;
    return strchr("+-=_/\\.,;:!?@#$%^&()[]{}><|~`\"'*", (char)c) != NULL;
}

static int sq_is_word_buf(const char *buf, int len, int pos) {
    if (pos < 0 || pos >= len) return 0;
    return !sq_is_word_sep((unsigned char)buf[pos]);
}

static int sq_word_left_buf(const char *buf, int len, int pos) {
    while (pos > 0 && !sq_is_word_buf(buf, len, sq_prev_cp_buf(buf, pos)))
        pos = sq_prev_cp_buf(buf, pos);
    while (pos > 0 && sq_is_word_buf(buf, len, sq_prev_cp_buf(buf, pos)))
        pos = sq_prev_cp_buf(buf, pos);
    return pos;
}

static int sq_word_right_buf(const char *buf, int len, int pos) {
    while (pos < len && !sq_is_word_buf(buf, len, pos))
        pos = sq_next_cp_buf(buf, len, pos);
    while (pos < len && sq_is_word_buf(buf, len, pos))
        pos = sq_next_cp_buf(buf, len, pos);
    return pos;
}

void cs_search_input_reset(CsSearchInput *si, const char *initial_text) {
    if (!si) return;
    si->query[0] = '\0';
    si->len = 0;
    si->pos = 0;
    si->view_start_byte = 0;
    si->mb_len = 0;
    memset(&si->mb_st, 0, sizeof(si->mb_st));

    if (initial_text && initial_text[0]) {
        snprintf(si->query, sizeof(si->query), "%s", initial_text);
        si->len = (int)strlen(si->query);
        si->pos = si->len;
    }
}

int cs_search_input_insert(CsSearchInput *si, int ch) {
    if (!si) return 0;

    unsigned char b = (unsigned char)ch;
    if (ch < 0 || ch > 255 || b < 0x20 || b == 0x7F) {
        si->mb_len = 0;
        memset(&si->mb_st, 0, sizeof(si->mb_st));
        return 0;
    }

    if (si->mb_len >= 4) {
        si->mb_len = 0;
        memset(&si->mb_st, 0, sizeof(si->mb_st));
    }
    si->mb_buf[si->mb_len++] = b;

    wchar_t wc;
    mbstate_t st_probe = si->mb_st;
    size_t n = mbrtowc(&wc, (char *)si->mb_buf, (size_t)si->mb_len, &st_probe);

    if (n == (size_t)-1) {
        si->mb_len = 0;
        memset(&si->mb_st, 0, sizeof(si->mb_st));
        return 0;
    }
    if (n == (size_t)-2) {
        return 0;
    }

    int char_bytes = (int)n;
    if (si->len + char_bytes + 1 > CS_SEARCH_MAX) {
        si->mb_len = 0;
        memset(&si->mb_st, 0, sizeof(si->mb_st));
        return 0;
    }

    memmove(si->query + si->pos + char_bytes,
            si->query + si->pos,
            (size_t)(si->len - si->pos + 1));
    memcpy(si->query + si->pos, si->mb_buf, (size_t)char_bytes);
    si->pos += char_bytes;
    si->len += char_bytes;

    si->mb_len = 0;
    memset(&si->mb_st, 0, sizeof(si->mb_st));
    return 1;
}

void cs_search_input_move_bol(CsSearchInput *si) {
    if (si) si->pos = 0;
}

void cs_search_input_move_eol(CsSearchInput *si) {
    if (si) si->pos = si->len;
}

void cs_search_input_move_left(CsSearchInput *si) {
    if (si) si->pos = sq_prev_cp_buf(si->query, si->pos);
}

void cs_search_input_move_right(CsSearchInput *si) {
    if (si) si->pos = sq_next_cp_buf(si->query, si->len, si->pos);
}

void cs_search_input_move_word_left(CsSearchInput *si) {
    if (si) si->pos = sq_word_left_buf(si->query, si->len, si->pos);
}

void cs_search_input_move_word_right(CsSearchInput *si) {
    if (si) si->pos = sq_word_right_buf(si->query, si->len, si->pos);
}

int cs_search_input_backspace(CsSearchInput *si) {
    if (!si || si->pos == 0) return 0;
    int prev = sq_prev_cp_buf(si->query, si->pos);
    int del = si->pos - prev;
    memmove(si->query + prev,
            si->query + si->pos,
            (size_t)(si->len - si->pos + 1));
    si->len -= del;
    si->pos = prev;
    return 1;
}

int cs_search_input_delete_forward(CsSearchInput *si) {
    if (!si || si->pos >= si->len) return 0;
    int next = sq_next_cp_buf(si->query, si->len, si->pos);
    int del = next - si->pos;
    memmove(si->query + si->pos,
            si->query + next,
            (size_t)(si->len - next + 1));
    si->len -= del;
    return 1;
}

int cs_search_input_delete_word_backward(CsSearchInput *si) {
    if (!si || si->pos == 0) return 0;
    int target = sq_word_left_buf(si->query, si->len, si->pos);
    int del = si->pos - target;
    memcpy(si->kill_buf, si->query + target, (size_t)del);
    si->kill_buf[del] = '\0';
    memmove(si->query + target,
            si->query + si->pos,
            (size_t)(si->len - si->pos + 1));
    si->len -= del;
    si->pos = target;
    return 1;
}

int cs_search_input_delete_word_forward(CsSearchInput *si) {
    if (!si || si->pos >= si->len) return 0;
    int target = sq_word_right_buf(si->query, si->len, si->pos);
    int del = target - si->pos;
    memcpy(si->kill_buf, si->query + si->pos, (size_t)del);
    si->kill_buf[del] = '\0';
    memmove(si->query + si->pos,
            si->query + target,
            (size_t)(si->len - target + 1));
    si->len -= del;
    return 1;
}

int cs_search_input_kill_eol(CsSearchInput *si) {
    if (!si || si->pos >= si->len) return 0;
    int del = si->len - si->pos;
    memcpy(si->kill_buf, si->query + si->pos, (size_t)del);
    si->kill_buf[del] = '\0';
    si->query[si->pos] = '\0';
    si->len = si->pos;
    return 1;
}

int cs_search_input_kill_bol(CsSearchInput *si) {
    if (!si || si->pos == 0) return 0;
    memcpy(si->kill_buf, si->query, (size_t)si->pos);
    si->kill_buf[si->pos] = '\0';
    memmove(si->query,
            si->query + si->pos,
            (size_t)(si->len - si->pos + 1));
    si->len -= si->pos;
    si->pos = 0;
    return 1;
}

int cs_search_input_yank(CsSearchInput *si) {
    if (!si) return 0;
    int ylen = (int)strlen(si->kill_buf);
    if (ylen == 0) return 0;
    if (si->len + ylen >= CS_SEARCH_MAX) return 0;
    memmove(si->query + si->pos + ylen,
            si->query + si->pos,
            (size_t)(si->len - si->pos + 1));
    memcpy(si->query + si->pos, si->kill_buf, (size_t)ylen);
    si->len += ylen;
    si->pos += ylen;
    return 1;
}

int cs_search_input_transpose(CsSearchInput *si) {
    if (!si || si->pos == 0 || si->len < 2) return 0;

    int left_start = sq_prev_cp_buf(
        si->query,
        (si->pos >= si->len) ? sq_prev_cp_buf(si->query, si->pos) : si->pos);
    int mid_start = sq_next_cp_buf(si->query, si->len, left_start);
    int right_end = sq_next_cp_buf(si->query, si->len, mid_start);

    if (left_start < 0 || right_end > si->len) return 0;

    int l_len = mid_start - left_start;
    int r_len = right_end - mid_start;
    char l_buf[4], r_buf[4];
    memcpy(l_buf, si->query + left_start, (size_t)l_len);
    memcpy(r_buf, si->query + mid_start,  (size_t)r_len);

    memcpy(si->query + left_start,         r_buf, (size_t)r_len);
    memcpy(si->query + left_start + r_len, l_buf, (size_t)l_len);
    si->pos = left_start + r_len + l_len;
    return 1;
}

static int sq_prev_cp(int pos) {
    return sq_prev_cp_buf(g_search_query, pos);
}

static int sq_next_cp(int pos) {
    return sq_next_cp_buf(g_search_query, g_search_len, pos);
}

static int sq_word_left(int pos) {
    return sq_word_left_buf(g_search_query, g_search_len, pos);
}

static int sq_word_right(int pos) {
    return sq_word_right_buf(g_search_query, g_search_len, pos);
}

static void sq_changed(void) {
    clear_selection();
    g_cursor = 0;
    g_offset = 0;
    g_search_query_changed = 1;
    clips_load();
}

static void search_save_restore_position(void) {
    g_search_restore_valid  = 1;
    g_search_restore_cursor = g_cursor;
    g_search_restore_offset = g_offset;
    g_search_restore_id     = (g_cursor >= 0 && g_cursor < g_nclips)
        ? g_clips[g_cursor].id
        : -1;
}

static void search_restore_position(void) {
    if (!g_search_restore_valid) return;

    int restored_cursor = -1;

    if (g_search_restore_id >= 0) {
        for (int i = 0; i < g_nclips; i++) {
            if (g_clips[i].id == g_search_restore_id) {
                restored_cursor = i;
                break;
            }
        }
    }

    if (restored_cursor < 0)
        restored_cursor = g_search_restore_cursor;

    if (g_nclips <= 0) {
        g_cursor = 0;
        g_offset = 0;
    } else {
        if (restored_cursor < 0) restored_cursor = 0;
        if (restored_cursor >= g_nclips) restored_cursor = g_nclips - 1;

        g_cursor = restored_cursor;
        g_offset = g_search_restore_offset;

        if (g_offset < 0) g_offset = 0;
        if (g_offset > g_cursor) g_offset = g_cursor;
    }

    g_search_restore_valid  = 0;
    g_search_restore_cursor = 0;
    g_search_restore_offset = 0;
    g_search_restore_id     = -1;
}

void search_clear(void) {
    g_search_query[0] = '\0';
    g_search_len = 0;
    g_search_pos = 0;
    g_search_view_start_byte = 0;
    g_search_active = 0;
    clear_selection();
    clips_load();
    search_restore_position();

    /* Normal mode must start from its own current item, never from the last
       Search result that happened to share the global list buffer. */
    int64_t current_id = (g_nclips > 0 && g_cursor >= 0 && g_cursor < g_nclips)
        ? g_clips[g_cursor].id : -1;
    detail_debounce_reset(&g_normal_detail, current_id);
    expiry_focus_reset(&g_normal_expiry, current_id);
}

void search_start(void) {
    if (!g_search_active && g_search_query[0] == '\0')
        search_save_restore_position();

    g_search_active = 1;
    g_search_len = (int)strlen(g_search_query);
    g_search_pos = g_search_len;

    /* Search has a separate detail/expiry timeline.  Seed it from the item
       currently under the cursor so entering Search cannot inherit stale
       debounce state from Normal mode. */
    int64_t current_id = (g_nclips > 0 && g_cursor >= 0 && g_cursor < g_nclips)
        ? g_clips[g_cursor].id : -1;
    detail_debounce_reset(&g_search_detail, current_id);
    expiry_focus_reset(&g_search_expiry, current_id);
}

int search_results_ready(void) {
    return g_search_query[0] != '\0';
}

void search_insert(int ch) {
    static unsigned char mb_buf[4];
    static int           mb_len = 0;
    static mbstate_t     mb_st  = {0};

    unsigned char b = (unsigned char)ch;
    if (b < 0x20 || b == 0x7F) {
        mb_len = 0;
        memset(&mb_st, 0, sizeof(mb_st));
        return;
    }

    if (mb_len >= 4) {
        mb_len = 0;
        memset(&mb_st, 0, sizeof(mb_st));
    }
    mb_buf[mb_len++] = b;

    wchar_t wc;
    mbstate_t st_probe = mb_st;
    size_t n = mbrtowc(&wc, (char *)mb_buf, (size_t)mb_len, &st_probe);

    if (n == (size_t)-1) {
        mb_len = 0;
        memset(&mb_st, 0, sizeof(mb_st));
        return;
    }
    if (n == (size_t)-2) {
        return;
    }

    int char_bytes = (int)n;

    if (g_search_len + char_bytes + 1 > CS_SEARCH_MAX) {
        mb_len = 0;
        memset(&mb_st, 0, sizeof(mb_st));
        return;
    }

    memmove(g_search_query + g_search_pos + char_bytes,
            g_search_query + g_search_pos,
            (size_t)(g_search_len - g_search_pos + 1));
    memcpy(g_search_query + g_search_pos, mb_buf, (size_t)char_bytes);
    g_search_pos += char_bytes;
    g_search_len += char_bytes;

    mb_len = 0;
    memset(&mb_st, 0, sizeof(mb_st));

    sq_changed();
}

void search_move_bol(void) { g_search_pos = 0; }
void search_move_eol(void) { g_search_pos = g_search_len; }
void search_move_left(void) { g_search_pos = sq_prev_cp(g_search_pos); }
void search_move_right(void) { g_search_pos = sq_next_cp(g_search_pos); }
void search_move_word_left(void) { g_search_pos = sq_word_left(g_search_pos); }
void search_move_word_right(void) { g_search_pos = sq_word_right(g_search_pos); }

void search_backspace(void) {
    if (g_search_pos == 0) return;
    int prev = sq_prev_cp(g_search_pos);
    int del  = g_search_pos - prev;
    memmove(g_search_query + prev,
            g_search_query + g_search_pos,
            (size_t)(g_search_len - g_search_pos + 1));
    g_search_len -= del;
    g_search_pos  = prev;
    sq_changed();
}

void search_delete_forward(void) {
    if (g_search_pos >= g_search_len) return;
    int next = sq_next_cp(g_search_pos);
    int del  = next - g_search_pos;
    memmove(g_search_query + g_search_pos,
            g_search_query + next,
            (size_t)(g_search_len - next + 1));
    g_search_len -= del;
    sq_changed();
}

void search_delete_word_backward(void) {
    if (g_search_pos == 0) return;
    int target = sq_word_left(g_search_pos);
    int del = g_search_pos - target;
    memcpy(g_kill_buf, g_search_query + target, (size_t)del);
    g_kill_buf[del] = '\0';
    memmove(g_search_query + target,
            g_search_query + g_search_pos,
            (size_t)(g_search_len - g_search_pos + 1));
    g_search_len -= del;
    g_search_pos  = target;
    sq_changed();
}

void search_delete_word_forward(void) {
    if (g_search_pos >= g_search_len) return;
    int target = sq_word_right(g_search_pos);
    int del = target - g_search_pos;
    memcpy(g_kill_buf, g_search_query + g_search_pos, (size_t)del);
    g_kill_buf[del] = '\0';
    memmove(g_search_query + g_search_pos,
            g_search_query + target,
            (size_t)(g_search_len - target + 1));
    g_search_len -= del;
    sq_changed();
}

void search_kill_eol(void) {
    if (g_search_pos >= g_search_len) return;
    int del = g_search_len - g_search_pos;
    memcpy(g_kill_buf, g_search_query + g_search_pos, (size_t)del);
    g_kill_buf[del] = '\0';
    g_search_query[g_search_pos] = '\0';
    g_search_len = g_search_pos;
    sq_changed();
}

void search_kill_bol(void) {
    if (g_search_pos == 0) return;
    memcpy(g_kill_buf, g_search_query, (size_t)g_search_pos);
    g_kill_buf[g_search_pos] = '\0';
    memmove(g_search_query,
            g_search_query + g_search_pos,
            (size_t)(g_search_len - g_search_pos + 1));
    g_search_len -= g_search_pos;
    g_search_pos  = 0;
    sq_changed();
}

void search_yank(void) {
    int ylen = (int)strlen(g_kill_buf);
    if (ylen == 0) return;
    if (g_search_len + ylen >= CS_SEARCH_MAX) return;
    memmove(g_search_query + g_search_pos + ylen,
            g_search_query + g_search_pos,
            (size_t)(g_search_len - g_search_pos + 1));
    memcpy(g_search_query + g_search_pos, g_kill_buf, (size_t)ylen);
    g_search_len += ylen;
    g_search_pos += ylen;
    sq_changed();
}

void search_transpose(void) {
    if (g_search_pos == 0 || g_search_len < 2) return;

    int left_start = sq_prev_cp(
        (g_search_pos >= g_search_len) ? sq_prev_cp(g_search_pos) : g_search_pos);
    int mid_start  = sq_next_cp(left_start);
    int right_end  = sq_next_cp(mid_start);

    if (left_start < 0 || right_end > g_search_len) return;

    int l_len = mid_start - left_start;
    int r_len = right_end - mid_start;
    char l_buf[4], r_buf[4];
    memcpy(l_buf, g_search_query + left_start, (size_t)l_len);
    memcpy(r_buf, g_search_query + mid_start,  (size_t)r_len);

    memcpy(g_search_query + left_start,         r_buf, (size_t)r_len);
    memcpy(g_search_query + left_start + r_len, l_buf, (size_t)l_len);
    g_search_pos = left_start + r_len + l_len;
    sq_changed();
}

void action_toggle_pin(void) {
    if (g_nclips == 0 || g_cursor < 0 || g_cursor >= g_nclips) return;
    Clip *c = &g_clips[g_cursor];
    int64_t cursor_id = c->id;

    int rc = cs_core_toggle_pin(&g_core, cursor_id, 5, NULL);
    if (rc == 0) {
        set_status_msg(" Cannot pin more than 5 items. ");
        return;
    }
    if (rc < 0) return;

    clips_load();

    for (int i = 0; i < g_nclips; i++) {
        if (g_clips[i].id == cursor_id) {
            g_cursor = i;
            break;
        }
    }
}

void action_delete(void) {
    if (g_nclips == 0) return;
    int n = sel_count();

    if (n == 0) {
        if (g_cursor >= 0 && g_cursor < g_nclips && g_clips[g_cursor].starred) {
            set_status_msg(" Pinned items cannot be deleted. Unpin first. ");
            return;
        }

        if (confirm_delete()) {
            int64_t active_before = cs_db_get_active_clip_id(g_db);
            int64_t id_to_delete = g_clips[g_cursor].id;
            db_delete(id_to_delete);
            sync_clipboard_if_active_was_deleted(active_before);
            clips_reload_and_focus_restored_active();
            set_status_msg(" Deleted item. ");
        }
    } else {
        if (selected_contains_pinned()) {
            set_status_msg(" Selection contains pinned items. Unpin them first. ");
            return;
        }

        char line1[64];
        snprintf(line1, sizeof(line1), "Delete %d selected items?", n);
        if (dialog_confirm("Confirm Multiple Deletion", line1,
                           "This action cannot be undone!", 0)) {
            int64_t active_before = cs_db_get_active_clip_id(g_db);

            if (g_sel_mode == SEL_RANGE) {
                int lo = g_sel_anchor < g_sel_pivot ? g_sel_anchor : g_sel_pivot;
                int hi = g_sel_anchor < g_sel_pivot ? g_sel_pivot  : g_sel_anchor;
                for (int i = hi; i >= lo; i--)
                    if (i < g_nclips) db_delete(g_clips[i].id);
            } else {
                for (int i = 0; i < g_num_selected; i++)
                    db_delete(g_selected_ids[i]);
            }

            clear_selection();
            sync_clipboard_if_active_was_deleted(active_before);
            clips_reload_and_focus_restored_active();
            char msg[64];
            snprintf(msg, sizeof(msg), " Deleted %d selected items. ", n);
            set_status_msg(msg);
        }
    }

    if (g_cursor >= g_nclips && g_nclips > 0) g_cursor = g_nclips - 1;
    if (g_cursor < 0) g_cursor = 0;
}

void db_touch_clip(int64_t id) {
    cs_core_touch_clip(&g_core, id);
}

