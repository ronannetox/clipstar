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
 * clipstar-gtk-model.c
 *
 * Zero-copy, zero-flicker virtualized GListModel wrappers over CsCore.view[]
 * and CsListMatch[] for GtkListView, plus fast PangoAttrList match highlighting.
 *
 * Keeping persistent row GObject identities across updates (emitting an in-place
 * "changed" signal for slots 0..min(old,new)-1 and items-changed ONLY for the
 * tail length delta) prevents GtkListView from tearing down visible row widgets,
 * which eliminates hover/selection flicker while typing search queries.
 */

#include "clipstar-gtk-internal.h"

#include <string.h>

/* =========================================================================
 * CsClipRowItem & CsClipListModel
 * ========================================================================= */

static guint clip_row_changed_signal = 0;

struct _CsClipRowItem {
    GObject          parent_instance;
    CsClipListModel *model;
    CsCore          *core;
    guint            position;
    int              pinned_count;
};

struct _CsClipListModel {
    GObject         parent_instance;
    CsCore         *core;
    int             pinned_count;
    guint           n_items;
    CsClipRowItem **slots;
    guint           slot_cap;
};

G_DEFINE_FINAL_TYPE(CsClipRowItem, cs_clip_row_item, G_TYPE_OBJECT)

static void cs_clip_row_item_dispose(GObject *obj) {
    CsClipRowItem *self = CS_CLIP_ROW_ITEM(obj);
    if (self->model && self->position < self->model->slot_cap &&
        self->model->slots[self->position] == self) {
        self->model->slots[self->position] = NULL;
    }
    self->model = NULL;
    G_OBJECT_CLASS(cs_clip_row_item_parent_class)->dispose(obj);
}

static void cs_clip_row_item_class_init(CsClipRowItemClass *klass) {
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = cs_clip_row_item_dispose;

    clip_row_changed_signal = g_signal_new(
        "changed",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_FIRST,
        0, NULL, NULL, NULL,
        G_TYPE_NONE, 0);
}

static void cs_clip_row_item_init(CsClipRowItem *self) {
    self->model        = NULL;
    self->core         = NULL;
    self->position     = 0;
    self->pinned_count = 0;
}

const Clip *cs_clip_row_item_get_clip(CsClipRowItem *item) {
    if (!item || !item->core || !item->core->view) return NULL;
    if ((int)item->position >= item->core->view_count) return NULL;
    return &item->core->view[item->position];
}

guint cs_clip_row_item_get_position(CsClipRowItem *item) {
    return item ? item->position : 0;
}

int cs_clip_row_item_get_pinned_count(CsClipRowItem *item) {
    return item ? item->pinned_count : 0;
}

static void cs_clip_list_model_iface_init(GListModelInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(
    CsClipListModel, cs_clip_list_model, G_TYPE_OBJECT,
    G_IMPLEMENT_INTERFACE(G_TYPE_LIST_MODEL, cs_clip_list_model_iface_init))

static void clip_model_ensure_slots(CsClipListModel *self, guint needed) {
    if (needed <= self->slot_cap) return;
    guint next_cap = self->slot_cap ? self->slot_cap : 64;
    while (next_cap < needed) next_cap *= 2;
    self->slots = g_renew(CsClipRowItem *, self->slots, next_cap);
    memset(self->slots + self->slot_cap, 0,
           (size_t)(next_cap - self->slot_cap) * sizeof(CsClipRowItem *));
    self->slot_cap = next_cap;
}

static GType cs_clip_list_model_get_item_type(GListModel *list) {
    (void)list;
    return CS_TYPE_CLIP_ROW_ITEM;
}

static guint cs_clip_list_model_get_n_items(GListModel *list) {
    CsClipListModel *self = CS_CLIP_LIST_MODEL(list);
    return self->n_items;
}

static gpointer cs_clip_list_model_get_item(GListModel *list, guint position) {
    CsClipListModel *self = CS_CLIP_LIST_MODEL(list);
    if (!self->core || position >= self->n_items) return NULL;

    clip_model_ensure_slots(self, position + 1);
    if (self->slots[position])
        return g_object_ref(self->slots[position]);

    CsClipRowItem *item = g_object_new(CS_TYPE_CLIP_ROW_ITEM, NULL);
    item->model        = self;
    item->core         = self->core;
    item->position     = position;
    item->pinned_count = self->pinned_count;
    self->slots[position] = item;
    return item;
}

static void cs_clip_list_model_iface_init(GListModelInterface *iface) {
    iface->get_item_type = cs_clip_list_model_get_item_type;
    iface->get_n_items   = cs_clip_list_model_get_n_items;
    iface->get_item      = cs_clip_list_model_get_item;
}

static void cs_clip_list_model_dispose(GObject *obj) {
    CsClipListModel *self = CS_CLIP_LIST_MODEL(obj);
    for (guint i = 0; i < self->slot_cap; i++) {
        if (self->slots[i]) {
            self->slots[i]->model = NULL;
            self->slots[i] = NULL;
        }
    }
    g_clear_pointer(&self->slots, g_free);
    self->slot_cap = 0;
    self->n_items  = 0;
    G_OBJECT_CLASS(cs_clip_list_model_parent_class)->dispose(obj);
}

static void cs_clip_list_model_class_init(CsClipListModelClass *klass) {
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = cs_clip_list_model_dispose;
}

static void cs_clip_list_model_init(CsClipListModel *self) {
    self->core         = NULL;
    self->pinned_count = 0;
    self->n_items      = 0;
    self->slots        = NULL;
    self->slot_cap     = 0;
}

static void cs_clip_list_model_recount_pinned(CsClipListModel *model) {
    int pinned = 0;
    if (model->core && model->core->view) {
        for (int i = 0; i < model->core->view_count; i++) {
            if (model->core->view[i].starred) pinned++;
            else break; /* pinned items are always sorted first */
        }
    }
    model->pinned_count = pinned;
}

CsClipListModel *cs_clip_list_model_new(CsCore *core) {
    CsClipListModel *model = g_object_new(CS_TYPE_CLIP_LIST_MODEL, NULL);
    model->core    = core;
    model->n_items = (core && core->view_count > 0) ? (guint)core->view_count : 0;
    cs_clip_list_model_recount_pinned(model);
    return model;
}

void cs_clip_list_model_notify_rebuilt(CsClipListModel *model, guint old_count) {
    (void)old_count;
    if (!model || !model->core) return;

    cs_clip_list_model_recount_pinned(model);

    guint prev_n = model->n_items;
    guint new_n  = model->core->view_count > 0 ? (guint)model->core->view_count : 0;
    guint common = prev_n < new_n ? prev_n : new_n;

    if (new_n < prev_n && model->slots) {
        guint lim = prev_n < model->slot_cap ? prev_n : model->slot_cap;
        for (guint i = new_n; i < lim; i++) {
            if (model->slots[i]) {
                model->slots[i]->model = NULL;
                model->slots[i] = NULL;
            }
        }
    }

    model->n_items = new_n;

    /* Emit items-changed ONLY for the tail delta so visible rows stay bound */
    if (new_n > prev_n) {
        g_list_model_items_changed(G_LIST_MODEL(model), prev_n, 0, new_n - prev_n);
    } else if (new_n < prev_n) {
        g_list_model_items_changed(G_LIST_MODEL(model), new_n, prev_n - new_n, 0);
    }

    /* Update live visible row items in place (zero teardown, zero flicker) */
    if (model->slots) {
        guint lim = common < model->slot_cap ? common : model->slot_cap;
        for (guint i = 0; i < lim; i++) {
            CsClipRowItem *it = model->slots[i];
            if (!it) continue;
            it->pinned_count = model->pinned_count;
            g_signal_emit(it, clip_row_changed_signal, 0);
        }
    }
}

/* =========================================================================
 * CsMultiRowItem & CsMultiListModel
 * ========================================================================= */

static guint multi_row_changed_signal = 0;

struct _CsMultiRowItem {
    GObject           parent_instance;
    CsMultiListModel *model;
    const char       *text;
    CsListMatch       match;
    guint             position;
    int               is_url_list;
};

struct _CsMultiListModel {
    GObject            parent_instance;
    char             **items;
    int                total_count;
    const CsListMatch *matches;
    guint              n_items;
    int                is_url_list;
    CsMultiRowItem   **slots;
    guint              slot_cap;
};

G_DEFINE_FINAL_TYPE(CsMultiRowItem, cs_multi_row_item, G_TYPE_OBJECT)

static void cs_multi_row_item_dispose(GObject *obj) {
    CsMultiRowItem *self = CS_MULTI_ROW_ITEM(obj);
    if (self->model && self->position < self->model->slot_cap &&
        self->model->slots[self->position] == self) {
        self->model->slots[self->position] = NULL;
    }
    self->model = NULL;
    G_OBJECT_CLASS(cs_multi_row_item_parent_class)->dispose(obj);
}

static void cs_multi_row_item_class_init(CsMultiRowItemClass *klass) {
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = cs_multi_row_item_dispose;

    multi_row_changed_signal = g_signal_new(
        "changed",
        G_TYPE_FROM_CLASS(klass),
        G_SIGNAL_RUN_FIRST,
        0, NULL, NULL, NULL,
        G_TYPE_NONE, 0);
}

static void cs_multi_row_item_init(CsMultiRowItem *self) {
    self->model       = NULL;
    self->text        = NULL;
    memset(&self->match, 0, sizeof(self->match));
    self->position    = 0;
    self->is_url_list = 0;
}

const char *cs_multi_row_item_get_text(CsMultiRowItem *item) {
    return (item && item->text) ? item->text : "";
}

const CsListMatch *cs_multi_row_item_get_match(CsMultiRowItem *item) {
    return item ? &item->match : NULL;
}

guint cs_multi_row_item_get_position(CsMultiRowItem *item) {
    return item ? item->position : 0;
}

int cs_multi_row_item_is_url(CsMultiRowItem *item) {
    return item ? item->is_url_list : 0;
}

static void cs_multi_list_model_iface_init(GListModelInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(
    CsMultiListModel, cs_multi_list_model, G_TYPE_OBJECT,
    G_IMPLEMENT_INTERFACE(G_TYPE_LIST_MODEL, cs_multi_list_model_iface_init))

static void multi_model_ensure_slots(CsMultiListModel *self, guint needed) {
    if (needed <= self->slot_cap) return;
    guint next_cap = self->slot_cap ? self->slot_cap : 32;
    while (next_cap < needed) next_cap *= 2;
    self->slots = g_renew(CsMultiRowItem *, self->slots, next_cap);
    memset(self->slots + self->slot_cap, 0,
           (size_t)(next_cap - self->slot_cap) * sizeof(CsMultiRowItem *));
    self->slot_cap = next_cap;
}

static void multi_row_sync_from_model(CsMultiRowItem *item, CsMultiListModel *m) {
    if (!item || !m || item->position >= m->n_items || !m->matches || !m->items) {
        if (item) {
            item->text = "";
            memset(&item->match, 0, sizeof(item->match));
        }
        return;
    }
    int orig = m->matches[item->position].index;
    item->text        = (orig >= 0 && orig < m->total_count && m->items[orig]) ? m->items[orig] : "";
    item->match       = m->matches[item->position];
    item->is_url_list = m->is_url_list;
}

static GType cs_multi_list_model_get_item_type(GListModel *list) {
    (void)list;
    return CS_TYPE_MULTI_ROW_ITEM;
}

static guint cs_multi_list_model_get_n_items(GListModel *list) {
    CsMultiListModel *self = CS_MULTI_LIST_MODEL(list);
    return self->n_items;
}

static gpointer cs_multi_list_model_get_item(GListModel *list, guint position) {
    CsMultiListModel *self = CS_MULTI_LIST_MODEL(list);
    if (position >= self->n_items || !self->matches || !self->items)
        return NULL;

    multi_model_ensure_slots(self, position + 1);
    if (self->slots[position])
        return g_object_ref(self->slots[position]);

    CsMultiRowItem *item = g_object_new(CS_TYPE_MULTI_ROW_ITEM, NULL);
    item->model    = self;
    item->position = position;
    multi_row_sync_from_model(item, self);
    self->slots[position] = item;
    return item;
}

static void cs_multi_list_model_iface_init(GListModelInterface *iface) {
    iface->get_item_type = cs_multi_list_model_get_item_type;
    iface->get_n_items   = cs_multi_list_model_get_n_items;
    iface->get_item      = cs_multi_list_model_get_item;
}

static void cs_multi_list_model_dispose(GObject *obj) {
    CsMultiListModel *self = CS_MULTI_LIST_MODEL(obj);
    for (guint i = 0; i < self->slot_cap; i++) {
        if (self->slots[i]) {
            self->slots[i]->model = NULL;
            self->slots[i] = NULL;
        }
    }
    g_clear_pointer(&self->slots, g_free);
    self->slot_cap = 0;
    self->n_items  = 0;
    G_OBJECT_CLASS(cs_multi_list_model_parent_class)->dispose(obj);
}

static void cs_multi_list_model_class_init(CsMultiListModelClass *klass) {
    GObjectClass *oc = G_OBJECT_CLASS(klass);
    oc->dispose = cs_multi_list_model_dispose;
}

static void cs_multi_list_model_init(CsMultiListModel *self) {
    self->items       = NULL;
    self->total_count = 0;
    self->matches     = NULL;
    self->n_items     = 0;
    self->is_url_list = 0;
    self->slots       = NULL;
    self->slot_cap    = 0;
}

CsMultiListModel *cs_multi_list_model_new(char **items, int total_count,
                                          const CsListMatch *matches, int view_count,
                                          int is_url_list) {
    CsMultiListModel *model = g_object_new(CS_TYPE_MULTI_LIST_MODEL, NULL);
    model->items       = items;
    model->total_count = total_count;
    model->matches     = matches;
    model->n_items     = view_count > 0 ? (guint)view_count : 0;
    model->is_url_list = is_url_list;
    return model;
}

void cs_multi_list_model_update(CsMultiListModel *model,
                                char **items, int total_count,
                                const CsListMatch *matches, int view_count) {
    if (!model) return;

    guint prev_n = model->n_items;
    guint new_n  = view_count > 0 ? (guint)view_count : 0;
    guint common = prev_n < new_n ? prev_n : new_n;

    if (new_n < prev_n && model->slots) {
        guint lim = prev_n < model->slot_cap ? prev_n : model->slot_cap;
        for (guint i = new_n; i < lim; i++) {
            if (model->slots[i]) {
                model->slots[i]->model = NULL;
                model->slots[i] = NULL;
            }
        }
    }

    model->items       = items;
    model->total_count = total_count;
    model->matches     = matches;
    model->n_items     = new_n;

    if (new_n > prev_n) {
        g_list_model_items_changed(G_LIST_MODEL(model), prev_n, 0, new_n - prev_n);
    } else if (new_n < prev_n) {
        g_list_model_items_changed(G_LIST_MODEL(model), new_n, prev_n - new_n, 0);
    }

    if (model->slots) {
        guint lim = common < model->slot_cap ? common : model->slot_cap;
        for (guint i = 0; i < lim; i++) {
            CsMultiRowItem *it = model->slots[i];
            if (!it) continue;
            multi_row_sync_from_model(it, model);
            g_signal_emit(it, multi_row_changed_signal, 0);
        }
    }
}

/* =========================================================================
 * Fast PangoAttrList builder for fuzzy match byte ranges
 * ========================================================================= */

PangoAttrList *cs_gtk_build_match_attrs(const char *utf8,
                                        const int *match_pos,
                                        const int *match_len,
                                        int match_count) {
    if (!utf8 || !match_pos || !match_len || match_count <= 0)
        return NULL;

    size_t slen = strlen(utf8);
    if (slen == 0) return NULL;

    PangoAttrList *attrs = pango_attr_list_new();
    for (int i = 0; i < match_count; i++) {
        int start = match_pos[i];
        int len   = match_len[i];
        if (start < 0 || len <= 0) continue;
        if ((size_t)start >= slen) continue;
        size_t end = (size_t)start + (size_t)len;
        if (end > slen) end = slen;

        PangoAttribute *bold = pango_attr_weight_new(PANGO_WEIGHT_BOLD);
        bold->start_index = (guint)start;
        bold->end_index   = (guint)end;
        pango_attr_list_insert(attrs, bold);

        PangoAttribute *ul = pango_attr_underline_new(PANGO_UNDERLINE_SINGLE);
        ul->start_index = (guint)start;
        ul->end_index   = (guint)end;
        pango_attr_list_insert(attrs, ul);
    }

    return attrs;
}

void cs_gtk_set_label_utf8(GtkLabel *label, const char *str) {
    if (!label) return;
    if (!str || !str[0]) {
        gtk_label_set_text(label, "");
        return;
    }
    if (g_utf8_validate(str, -1, NULL)) {
        gtk_label_set_text(label, str);
        return;
    }
    char *safe = g_utf8_make_valid(str, -1);
    gtk_label_set_text(label, safe ? safe : "");
    g_free(safe);
}

void cs_gtk_set_label_utf8_highlighted(GtkLabel *label,
                                       const char *str,
                                       const int *match_pos,
                                       const int *match_len,
                                       int match_count) {
    if (!label) return;
    if (!str || !str[0]) {
        gtk_label_set_text(label, "");
        gtk_label_set_attributes(label, NULL);
        return;
    }
    if (g_utf8_validate(str, -1, NULL)) {
        gtk_label_set_text(label, str);
        PangoAttrList *attrs = (match_count > 0 && match_pos && match_len)
            ? cs_gtk_build_match_attrs(str, match_pos, match_len, match_count)
            : NULL;
        gtk_label_set_attributes(label, attrs);
        if (attrs) pango_attr_list_unref(attrs);
        return;
    }
    char *safe = g_utf8_make_valid(str, -1);
    gtk_label_set_text(label, safe ? safe : "");
    gtk_label_set_attributes(label, NULL);
    g_free(safe);
}

char *cs_gtk_utf8_trunc_dup(const char *str, int max_chars) {
    if (!str || !str[0] || max_chars <= 0) return g_strdup("");
    char *owned = NULL;
    const char *valid = str;
    if (!g_utf8_validate(str, -1, NULL)) {
        owned = g_utf8_make_valid(str, -1);
        valid = owned ? owned : "";
    }
    const char *p = valid;
    int n = 0;
    while (*p && n < max_chars) {
        p = g_utf8_next_char(p);
        n++;
    }
    char *res = (*p)
        ? g_strdup_printf("%.*s…", (int)(p - valid), valid)
        : g_strdup(valid);
    g_free(owned);
    return res;
}
