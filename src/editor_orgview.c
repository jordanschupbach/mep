#include "editor_orgview.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "editor_state.h"
#include "gfx/input.h"

// --- Small sets and lists ---------------------------------------------------

static size_t intset_lower_bound(const EditorOrgIntSet *set, int value) {
    size_t lo = 0, hi = set->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (set->items[mid] < value) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool editor_org_intset_has(const EditorOrgIntSet *set, int value) {
    size_t i = intset_lower_bound(set, value);
    return i < set->len && set->items[i] == value;
}

void editor_org_intset_add(EditorOrgIntSet *set, int value) {
    size_t i = intset_lower_bound(set, value);
    if (i < set->len && set->items[i] == value) return;
    array_insert(set, i, value);
}

bool editor_org_intset_remove(EditorOrgIntSet *set, int value) {
    size_t i = intset_lower_bound(set, value);
    if (i >= set->len || set->items[i] != value) return false;
    array_remove(set, i);
    return true;
}

void editor_org_intset_clear(EditorOrgIntSet *set) { array_clear(set); }

void editor_org_intset_free(EditorOrgIntSet *set) { array_free(set); }

static void strlist_copy_into(StrList *dst, const StrList *src) {
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

static bool strlist_has(const StrList *l, StrView v) {
    for (size_t i = 0; i < l->len; i++)
        if (sv_eq(str_view(&l->items[i]), v)) return true;
    return false;
}

static void strlist_erase_at(StrList *l, size_t i) {
    str_free(&l->items[i]);
    memmove(&l->items[i], &l->items[i + 1], (l->len - i - 1) * sizeof *l->items);
    l->len--;
}

// --- The store ---------------------------------------------------------------

static void kanban_free(KanbanSession *s) {
    org_outline_free(&s->outline);
    str_free(&s->edit_buffer);
    free(s);
}

static void gantt_free(GanttSession *s) {
    org_outline_free(&s->outline);
    editor_org_intset_free(&s->collapsed_headlines);
    org_timestamp_free(&s->drag_orig_scheduled);
    org_timestamp_free(&s->drag_orig_deadline);
    str_free(&s->edit_buffer);
    free(s);
}

EditorOrgViewMode editor_orgview_mode(const EditorState *editor, int buffer_id) {
    const int *mode = intmap_get(&editor->org_view_mode_, (uint64_t)buffer_id);
    return mode ? (EditorOrgViewMode)*mode : EDITOR_ORG_VIEW_TEXT;
}

static void set_view_mode(EditorState *editor, int buffer_id, EditorOrgViewMode mode) {
    IntMap *map = &editor->org_view_mode_;
    if (!map->core.value_size) intmap_init(map, sizeof(int));
    bool added;
    int *slot = intmap_put(map, (uint64_t)buffer_id, &added);
    *slot = (int)mode;
}

KanbanSession *editor_kanban_find(const EditorState *editor, int buffer_id) {
    KanbanSession **slot = intmap_get(&editor->kanban_views_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

GanttSession *editor_gantt_find(const EditorState *editor, int buffer_id) {
    GanttSession **slot = intmap_get(&editor->gantt_views_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

// The buffer's session, made with its defaults when it has none yet.
static KanbanSession *kanban_get(EditorState *editor, int buffer_id) {
    KanbanSession *s = editor_kanban_find(editor, buffer_id);
    if (s) return s;
    s = xcalloc(1, sizeof *s);
    org_outline_init(&s->outline);
    s->editing_headline_index = -1;
    s->drag_headline_index = -1;
    s->drag_column_index = -1;
    s->column_drop_slot = -1;
    s->drop_column = -1;
    s->drop_row = -1;
    IntMap *map = &editor->kanban_views_;
    if (!map->core.value_size) intmap_init(map, sizeof(KanbanSession *));
    bool added;
    KanbanSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    *slot = s;
    return s;
}

static GanttSession *gantt_get(EditorState *editor, int buffer_id) {
    GanttSession *s = editor_gantt_find(editor, buffer_id);
    if (s) return s;
    s = xcalloc(1, sizeof *s);
    org_outline_init(&s->outline);
    s->pixels_per_day = 24.0f;
    s->ruler_scale = EDITOR_GANTT_DAYS;
    s->label_col_w = (float)EDITOR_GANTT_LABEL_COL_W;
    s->drag_headline_index = -1;
    s->drag_mode = EDITOR_GANTT_DRAG_MOVE;
    org_timestamp_init(&s->drag_orig_scheduled);
    org_timestamp_init(&s->drag_orig_deadline);
    s->editing_headline_index = -1;
    IntMap *map = &editor->gantt_views_;
    if (!map->core.value_size) intmap_init(map, sizeof(GanttSession *));
    bool added;
    GanttSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    *slot = s;
    return s;
}

void editor_orgview_free_all(EditorState *editor) {
    for (size_t i = 0; i < intmap_len(&editor->kanban_views_); i++)
        kanban_free(*(KanbanSession **)intmap_value_at(&editor->kanban_views_, i));
    intmap_free(&editor->kanban_views_);
    for (size_t i = 0; i < intmap_len(&editor->gantt_views_); i++)
        gantt_free(*(GanttSession **)intmap_value_at(&editor->gantt_views_, i));
    intmap_free(&editor->gantt_views_);
    intmap_free(&editor->org_view_mode_);
}

// --- Buffer access -----------------------------------------------------------

static int line_count(const EditorOrgHost *host) { return (int)host->lines(host->ctx)->len; }

static StrView line_at(const EditorOrgHost *host, int row) {
    return str_view(&host->lines(host->ctx)->items[(size_t)row]);
}

// Re-parses `outline` from the buffer's current lines.
static void reparse(const EditorOrgHost *host, OrgDocOutline *outline) {
    const StrList *lines = host->lines(host->ctx);
    StrView *views = xmalloc((lines->len ? lines->len : 1) * sizeof *views);
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    OrgDocOutline fresh;
    org_outline_init(&fresh);
    org_parse_outline(views, lines->len, &fresh);
    free(views);
    org_outline_free(outline);
    *outline = fresh;
}

static int find_todo_line(const EditorOrgHost *host) {
    const StrList *lines = host->lines(host->ctx);
    StrView *views = xmalloc((lines->len ? lines->len : 1) * sizeof *views);
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    int index = org_find_todo_line_index(views, lines->len);
    free(views);
    return index;
}

// Replaces lines [start, end) with the single line `text` (or with nothing
// when `text` is NULL).
static void replace_with(const EditorOrgHost *host, int start, int end, const Str *text) {
    StrList with = {0};
    if (text) strlist_push(&with, str_view(text));
    host->replace_lines(host->ctx, start, end, &with);
    strlist_free(&with);
}

static void set_status(EditorState *editor, const char *text) { str_set(&editor->status_message_, sv_from_cstr(text)); }

static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static float clamp_float(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }

static int min_int(int a, int b) { return b < a ? b : a; }

static int max_int(int a, int b) { return a < b ? b : a; }

// --- Read helpers --------------------------------------------------------------

void editor_kanban_columns(const KanbanSession *session, StrList *out) {
    if (!session) return;
    strlist_copy_into(out, &session->outline.todo_keywords);
    strlist_copy_into(out, &session->outline.done_keywords);
}

void editor_kanban_cards_in_column(const KanbanSession *session, int column, OrgIntArray *out) {
    if (!session) return;
    StrList cols = {0};
    editor_kanban_columns(session, &cols);
    if (column >= 0 && column < (int)cols.len) {
        StrView kw = str_view(&cols.items[(size_t)column]);
        const OrgDocOutline *outline = &session->outline;
        for (size_t i = 0; i < outline->headlines.len; i++)
            if (sv_eq(str_view(&outline->headlines.items[i].todo_keyword), kw)) array_push(out, (int)i);
    }
    strlist_free(&cols);
}

void editor_gantt_rows(const GanttSession *session, OrgIntArray *out) {
    if (!session) return;
    const OrgDocOutline *outline = &session->outline;
    for (size_t i = 0; i < outline->headlines.len; i++) {
        if (!outline->headlines.items[i].scheduled.present) continue;
        bool hidden = false;
        for (int parent = outline->headlines.items[i].parent_index; parent >= 0;
             parent = outline->headlines.items[(size_t)parent].parent_index) {
            if (editor_org_intset_has(&session->collapsed_headlines, parent)) {
                hidden = true;
                break;
            }
        }
        if (!hidden) array_push(out, (int)i);
    }
}

// --- Opening and closing -------------------------------------------------------

void editor_orgview_open_kanban(EditorState *editor, const EditorOrgHost *host) {
    if (!host->is_org_buffer) {
        set_status(editor, "Kanban view requires a .org buffer");
        return;
    }
    int buffer_id = host->buffer_id;
    KanbanSession *sess = kanban_get(editor, buffer_id);  // keeps prior UI state if already viewed
    sess->buffer_id = buffer_id;
    reparse(host, &sess->outline);
    sess->editing = false;
    set_view_mode(editor, buffer_id, EDITOR_ORG_VIEW_KANBAN);
    editor->pending_g_ = false;
    str_clear(&editor->status_message_);
    host->sync_mode(host->ctx);
}

void editor_orgview_open_gantt(EditorState *editor, const EditorOrgHost *host) {
    if (!host->is_org_buffer) {
        set_status(editor, "Gantt view requires a .org buffer");
        return;
    }
    int buffer_id = host->buffer_id;
    GanttSession *sess = gantt_get(editor, buffer_id);
    sess->buffer_id = buffer_id;
    reparse(host, &sess->outline);
    if (sess->anchor_day == 0) {
        // First open for this buffer: start the view a few days before the
        // earliest SCHEDULED date rather than at the 1970 epoch. A later
        // toggle back in keeps whatever anchor_day the user panned to.
        long long earliest = 0;
        bool found = false;
        for (size_t i = 0; i < sess->outline.headlines.len; i++) {
            const OrgDocHeadline *h = &sess->outline.headlines.items[i];
            if (!h->scheduled.present) continue;
            long long d = org_day_number(h->scheduled.year, h->scheduled.month, h->scheduled.day);
            if (!found || d < earliest) {
                earliest = d;
                found = true;
            }
        }
        if (found) sess->anchor_day = earliest - 3;
    }
    set_view_mode(editor, buffer_id, EDITOR_ORG_VIEW_GANTT);
    editor->pending_g_ = false;
    str_clear(&editor->status_message_);
    host->sync_mode(host->ctx);
}

void editor_orgview_close(EditorState *editor, const EditorOrgHost *host) {
    set_view_mode(editor, host->buffer_id, EDITOR_ORG_VIEW_TEXT);
    editor->pending_g_ = false;
    host->sync_mode(host->ctx);
}

// --- Kanban edits --------------------------------------------------------------

void editor_kanban_set_card_column(EditorState *editor, const EditorOrgHost *host, int index, StrView keyword) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    Str line = {0};
    org_rewrite_headline_keyword(line_at(host, h->line_start), keyword, &sess->outline.todo_keywords,
                                 &sess->outline.done_keywords, &line);
    replace_with(host, h->line_start, h->line_start + 1, &line);
    str_free(&line);
    reparse(host, &sess->outline);
}

void editor_kanban_move_card_before(EditorState *editor, const EditorOrgHost *host, int index, int before) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return;
    int n = (int)sess->outline.headlines.len;
    if (index < 0 || index >= n || before == index) return;
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    int dest_row;
    if (before < 0 || before >= n) {
        dest_row = line_count(host) - 1;
    } else {
        const OrgDocHeadline *target = &sess->outline.headlines.items[(size_t)before];
        if (target->line_start >= h->line_start && target->line_start <= h->line_end) return;  // inside its own subtree
        dest_row = target->line_start - 1;
    }
    host->move_lines(host->ctx, h->line_start, h->line_end, dest_row);
    reparse(host, &sess->outline);
}

static void rename_headline(const EditorOrgHost *host, OrgDocOutline *outline, int index, StrView title) {
    const OrgDocHeadline *h = &outline->headlines.items[(size_t)index];
    Str line = {0};
    org_format_headline_line(h->level, str_view(&h->todo_keyword), h->priority, title, &h->tags, &line);
    replace_with(host, h->line_start, h->line_start + 1, &line);
    str_free(&line);
    reparse(host, outline);
}

void editor_kanban_rename_card(EditorState *editor, const EditorOrgHost *host, int index, StrView title) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    rename_headline(host, &sess->outline, index, title);
}

int editor_kanban_new_card(EditorState *editor, const EditorOrgHost *host, StrView keyword, StrView title) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return -1;
    StrList no_tags = {0};
    Str line = {0};
    org_format_headline_line(1, keyword, 0, title, &no_tags, &line);
    int end = line_count(host);
    replace_with(host, end, end, &line);
    str_free(&line);
    reparse(host, &sess->outline);
    return (int)sess->outline.headlines.len - 1;
}

void editor_kanban_begin_rename_new_card(EditorState *editor, const EditorOrgHost *host, int index) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    sess->editing_headline_index = index;
    str_clear(&sess->edit_buffer);
    sess->edit_cursor = 0;
    sess->editing = true;
    editor->mode_ = EDITOR_MODE_KANBAN_INSERT;
}

void editor_kanban_delete_card(EditorState *editor, const EditorOrgHost *host, int index) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    replace_with(host, h->line_start, h->line_end + 1, NULL);
    reparse(host, &sess->outline);
}

// Writes `#+TODO:` from the two lists over line `index`.
static void write_todo_line(const EditorOrgHost *host, int index, const StrList *todo, const StrList *done) {
    Str line = {0};
    org_format_todo_line(todo, done, &line);
    replace_with(host, index, index + 1, &line);
    str_free(&line);
}

void editor_kanban_ensure_todo_line(EditorState *editor, const EditorOrgHost *host) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return;
    if (find_todo_line(host) >= 0) return;
    StrList todo = {0}, done = {0};
    strlist_push(&todo, SV_LIT("TODO"));
    strlist_push(&done, SV_LIT("DONE"));
    Str line = {0};
    org_format_todo_line(&todo, &done, &line);
    replace_with(host, 0, 0, &line);
    str_free(&line);
    strlist_free(&todo);
    strlist_free(&done);
    reparse(host, &sess->outline);
}

int editor_kanban_add_column(EditorState *editor, const EditorOrgHost *host, StrView name) {
    editor_kanban_ensure_todo_line(editor, host);
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return -1;
    StrList columns = {0};
    editor_kanban_columns(sess, &columns);
    bool exists = strlist_has(&columns, name);
    strlist_free(&columns);
    if (exists) {
        str_clear(&editor->status_message_);
        str_appendf(&editor->status_message_, "Column \"%.*s\" already exists", (int)name.len, name.ptr);
        return -1;
    }
    int line_idx = find_todo_line(host);
    if (line_idx < 0) return -1;
    StrList new_todo = {0};
    strlist_copy_into(&new_todo, &sess->outline.todo_keywords);
    strlist_push(&new_todo, name);
    write_todo_line(host, line_idx, &new_todo, &sess->outline.done_keywords);
    reparse(host, &sess->outline);
    str_clear(&editor->status_message_);
    int index = (int)new_todo.len - 1;
    strlist_free(&new_todo);
    return index;
}

void editor_kanban_rename_column(EditorState *editor, const EditorOrgHost *host, int column, StrView name) {
    editor_kanban_ensure_todo_line(editor, host);
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return;
    StrList columns = {0};
    editor_kanban_columns(sess, &columns);
    if (column < 0 || column >= (int)columns.len || name.len == 0) {
        strlist_free(&columns);
        return;
    }
    Str old_name = str_from(str_view(&columns.items[(size_t)column]));
    bool same = sv_eq(str_view(&old_name), name);
    bool taken = !same && strlist_has(&columns, name);
    strlist_free(&columns);
    if (same || taken) {
        if (taken) {
            str_clear(&editor->status_message_);
            str_appendf(&editor->status_message_, "Column \"%.*s\" already exists", (int)name.len, name.ptr);
        }
        str_free(&old_name);
        return;
    }

    // Keep the OLD keyword lists: every existing headline line still holds
    // the old token, so the rewrite needs them to find and replace it.
    StrList old_todo = {0}, old_done = {0};
    strlist_copy_into(&old_todo, &sess->outline.todo_keywords);
    strlist_copy_into(&old_done, &sess->outline.done_keywords);
    for (size_t i = 0; i < sess->outline.headlines.len; i++) {
        const OrgDocHeadline *h = &sess->outline.headlines.items[i];
        if (!sv_eq(str_view(&h->todo_keyword), str_view(&old_name))) continue;
        Str line = {0};
        org_rewrite_headline_keyword(line_at(host, h->line_start), name, &old_todo, &old_done, &line);
        replace_with(host, h->line_start, h->line_start + 1, &line);
        str_free(&line);
    }

    bool todo_side = column < (int)old_todo.len;
    StrList new_todo = {0}, new_done = {0};
    strlist_copy_into(&new_todo, &old_todo);
    strlist_copy_into(&new_done, &old_done);
    if (todo_side) str_set(&new_todo.items[(size_t)column], name);
    else str_set(&new_done.items[(size_t)(column - (int)old_todo.len)], name);
    int line_idx = find_todo_line(host);
    if (line_idx >= 0) write_todo_line(host, line_idx, &new_todo, &new_done);
    reparse(host, &sess->outline);
    str_clear(&editor->status_message_);
    strlist_free(&old_todo);
    strlist_free(&old_done);
    strlist_free(&new_todo);
    strlist_free(&new_done);
    str_free(&old_name);
}

void editor_kanban_move_column(EditorState *editor, const EditorOrgHost *host, int column, int before) {
    // A board with no explicit sequence still shows the default TODO/DONE
    // columns; write that sequence out first so the reorder persists.
    editor_kanban_ensure_todo_line(editor, host);
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return;
    StrList columns = {0};
    editor_kanban_columns(sess, &columns);
    int count = (int)columns.len;
    if (column < 0 || column >= count || before < 0 || before > count || before == column || before == column + 1) {
        strlist_free(&columns);
        return;
    }

    // `before` names a gap in the pre-move order; removing an item to its
    // left shifts that gap left by one.
    Str moved = columns.items[(size_t)column];
    memmove(&columns.items[(size_t)column], &columns.items[(size_t)column + 1],
            (columns.len - (size_t)column - 1) * sizeof *columns.items);
    columns.len--;
    if (before > column) --before;
    memmove(&columns.items[(size_t)before + 1], &columns.items[(size_t)before],
            (columns.len - (size_t)before) * sizeof *columns.items);
    columns.items[(size_t)before] = moved;
    columns.len++;

    // Org's TODO syntax has one fixed separator. Keeping it at the same
    // position keeps the dragged order exactly; a keyword crossing it
    // becomes TODO/DONE.
    size_t todo_count = sess->outline.todo_keywords.len;
    StrList new_todo = {0}, new_done = {0};
    for (size_t i = 0; i < columns.len; i++) strlist_push(i < todo_count ? &new_todo : &new_done, str_view(&columns.items[i]));
    strlist_free(&columns);
    int line_idx = find_todo_line(host);
    if (line_idx >= 0) {
        write_todo_line(host, line_idx, &new_todo, &new_done);
        reparse(host, &sess->outline);
        sess->focused_column = before;
        sess->focused_row = 0;
        str_clear(&editor->status_message_);
    }
    strlist_free(&new_todo);
    strlist_free(&new_done);
}

void editor_kanban_delete_column(EditorState *editor, const EditorOrgHost *host, int column) {
    editor_kanban_ensure_todo_line(editor, host);
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) return;
    StrList columns = {0};
    editor_kanban_columns(sess, &columns);
    if (column < 0 || column >= (int)columns.len) {
        strlist_free(&columns);
        return;
    }
    if (columns.len <= 1) {
        set_status(editor, "Can't delete the last column");
        strlist_free(&columns);
        return;
    }
    OrgIntArray cards = {0};
    editor_kanban_cards_in_column(sess, column, &cards);
    if (cards.len) {
        StrView name = str_view(&columns.items[(size_t)column]);
        str_clear(&editor->status_message_);
        str_appendf(&editor->status_message_, "Move %zu card(s) out of \"%.*s\" before deleting it", cards.len, (int)name.len,
                    name.ptr);
        array_free(&cards);
        strlist_free(&columns);
        return;
    }
    array_free(&cards);
    strlist_free(&columns);
    StrList new_todo = {0}, new_done = {0};
    strlist_copy_into(&new_todo, &sess->outline.todo_keywords);
    strlist_copy_into(&new_done, &sess->outline.done_keywords);
    if (column < (int)new_todo.len) strlist_erase_at(&new_todo, (size_t)column);
    else strlist_erase_at(&new_done, (size_t)(column - (int)sess->outline.todo_keywords.len));
    int line_idx = find_todo_line(host);
    if (line_idx >= 0) {
        write_todo_line(host, line_idx, &new_todo, &new_done);
        reparse(host, &sess->outline);
        str_clear(&editor->status_message_);
    }
    strlist_free(&new_todo);
    strlist_free(&new_done);
}

// --- Gantt edits ---------------------------------------------------------------

void editor_gantt_shift_headline(EditorState *editor, const EditorOrgHost *host, int index, int delta_days) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    if (h->planning_line < 0) return;
    Str line = str_from(line_at(host, h->planning_line));
    OrgDocTimestamp shifted;
    org_timestamp_init(&shifted);
    if (h->scheduled.present) {
        org_shift_timestamp(&h->scheduled, delta_days, &shifted);
        Str next = {0};
        org_rewrite_timestamp_in_line(str_view(&line), false, &shifted, &next);
        str_free(&line);
        line = next;
    }
    if (h->deadline.present) {
        org_shift_timestamp(&h->deadline, delta_days, &shifted);
        Str next = {0};
        org_rewrite_timestamp_in_line(str_view(&line), true, &shifted, &next);
        str_free(&line);
        line = next;
    }
    org_timestamp_free(&shifted);
    replace_with(host, h->planning_line, h->planning_line + 1, &line);
    str_free(&line);
    reparse(host, &sess->outline);
}

void editor_gantt_set_headline_date(EditorState *editor, const EditorOrgHost *host, int index, bool is_deadline,
                                    long long new_day) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    if (h->planning_line < 0 || !h->scheduled.present) return;

    OrgDocTimestamp new_ts;
    org_timestamp_init(&new_ts);
    Str line = {0};
    if (!is_deadline) {
        if (h->deadline.present) {
            long long deadline_day = org_day_number(h->deadline.year, h->deadline.month, h->deadline.day);
            if (new_day >= deadline_day) return;  // the start can't pass the end
        }
        org_timestamp_copy(&new_ts, &h->scheduled);
        org_date_from_day_number(new_day, &new_ts.year, &new_ts.month, &new_ts.day);
        org_rewrite_timestamp_in_line(line_at(host, h->planning_line), false, &new_ts, &line);
    } else {
        long long scheduled_day = org_day_number(h->scheduled.year, h->scheduled.month, h->scheduled.day);
        if (new_day <= scheduled_day) return;  // the end can't come before the start
        if (h->deadline.present) org_timestamp_copy(&new_ts, &h->deadline);
        org_date_from_day_number(new_day, &new_ts.year, &new_ts.month, &new_ts.day);
        new_ts.present = true;
        if (h->deadline.present) {
            org_rewrite_timestamp_in_line(line_at(host, h->planning_line), true, &new_ts, &line);
        } else {
            Str stamp = {0};
            org_format_timestamp(&new_ts, &stamp);
            str_set(&line, line_at(host, h->planning_line));
            str_append(&line, SV_LIT(" DEADLINE: "));
            str_append(&line, str_view(&stamp));
            str_free(&stamp);
        }
    }
    org_timestamp_free(&new_ts);
    replace_with(host, h->planning_line, h->planning_line + 1, &line);
    str_free(&line);
    reparse(host, &sess->outline);
}

// A line without its leading spaces.
static StrView strip_spaces(StrView line) {
    size_t i = 0;
    while (i < line.len && line.ptr[i] == ' ') i++;
    return sv_tail(line, i);
}

void editor_gantt_set_headline_progress(EditorState *editor, const EditorOrgHost *host, int index, int progress) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    progress = clamp_int(progress, 0, 100);
    const OrgDocHeadline *h = &sess->outline.headlines.items[(size_t)index];
    int insert_at = h->line_start + 1;
    if (h->planning_line >= 0) insert_at = h->planning_line + 1;
    Str property = str_printf(":PROGRESS: %d", progress);
    if (insert_at < line_count(host) && sv_eq(strip_spaces(line_at(host, insert_at)), SV_LIT(":PROPERTIES:"))) {
        for (int row = insert_at + 1; row < line_count(host) && !sv_eq(strip_spaces(line_at(host, row)), SV_LIT(":END:")); ++row) {
            StrView text = strip_spaces(line_at(host, row));
            if (sv_starts_with(text, SV_LIT(":PROGRESS:")) || sv_starts_with(text, SV_LIT(":progress:"))) {
                replace_with(host, row, row + 1, &property);
                str_free(&property);
                reparse(host, &sess->outline);
                return;
            }
        }
        int end = insert_at + 1;
        while (end < line_count(host) && !sv_eq(strip_spaces(line_at(host, end)), SV_LIT(":END:"))) ++end;
        replace_with(host, end, end, &property);
    } else {
        StrList with = {0};
        strlist_push(&with, SV_LIT(":PROPERTIES:"));
        strlist_push(&with, str_view(&property));
        strlist_push(&with, SV_LIT(":END:"));
        host->replace_lines(host->ctx, insert_at, insert_at, &with);
        strlist_free(&with);
    }
    str_free(&property);
    reparse(host, &sess->outline);
}

void editor_gantt_begin_rename(EditorState *editor, const EditorOrgHost *host, int index) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    sess->editing_headline_index = index;
    str_set(&sess->edit_buffer, str_view(&sess->outline.headlines.items[(size_t)index].title));
    sess->edit_cursor = (int)sess->edit_buffer.len;
    sess->editing = true;
    editor->mode_ = EDITOR_MODE_GANTT_INSERT;
}

void editor_gantt_rename_headline(EditorState *editor, const EditorOrgHost *host, int index, StrView title) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess || index < 0 || index >= (int)sess->outline.headlines.len) return;
    rename_headline(host, &sess->outline, index, title);
}

// --- Keys ----------------------------------------------------------------------

static bool held(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

static bool shift_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT); }

static bool control_down(void) { return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL); }

// Shift+H/L: moves the focused card one column over, keeping the focused
// board row (clamped to the new column's length).
static void move_card_sideways(EditorState *editor, const EditorOrgHost *host, KanbanSession *sess, const StrList *columns,
                               const OrgIntArray *cards, int new_column) {
    int hi = cards->items[(size_t)sess->focused_row];
    int desired_row = sess->focused_row;
    editor_kanban_set_card_column(editor, host, hi, str_view(&columns->items[(size_t)new_column]));
    sess->focused_column = new_column;
    OrgIntArray moved = {0};
    editor_kanban_cards_in_column(sess, new_column, &moved);
    sess->focused_row = moved.len == 0 ? 0 : min_int(desired_row, (int)moved.len - 1);
    array_free(&moved);
}

static void kanban_normal_keys(EditorState *editor, const EditorOrgHost *host, KanbanSession *sess, const StrList *columns,
                               OrgIntArray *cards) {
    bool shift = shift_down();
    // Shift+H/L moves the focused card; plain H/L (or the arrows) only
    // moves focus. Separate branches since both would otherwise fire off
    // the same H/L press.
    if (shift && held(GFX_KEY_H) && cards->len && sess->focused_column > 0) {
        move_card_sideways(editor, host, sess, columns, cards, sess->focused_column - 1);
        return;
    }
    if (shift && held(GFX_KEY_L) && cards->len && sess->focused_column + 1 < (int)columns->len) {
        move_card_sideways(editor, host, sess, columns, cards, sess->focused_column + 1);
        return;
    }
    if (!shift && (held(GFX_KEY_H) || held(GFX_KEY_LEFT))) {
        sess->focused_column = max_int(0, sess->focused_column - 1);
        sess->focused_row = 0;
    }
    if (!shift && (held(GFX_KEY_L) || held(GFX_KEY_RIGHT))) {
        sess->focused_column = min_int((int)columns->len - 1, sess->focused_column + 1);
        sess->focused_row = 0;
    }
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) {
        if (cards->len) sess->focused_row = min_int((int)cards->len - 1, sess->focused_row + 1);
    }
    if (held(GFX_KEY_K) || held(GFX_KEY_UP)) sess->focused_row = max_int(0, sess->focused_row - 1);

    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (cp == ':') {
            host->enter_command(host->ctx);
            return;
        } else if (cp == host->leader && host->which_key_bound) {
            host->trigger_which_key(host->ctx);
            return;
        } else if (cp == 'i' && cards->len) {
            int hi = cards->items[(size_t)sess->focused_row];
            sess->editing_headline_index = hi;
            str_set(&sess->edit_buffer, str_view(&sess->outline.headlines.items[(size_t)hi].title));
            sess->edit_cursor = (int)sess->edit_buffer.len;
            sess->editing = true;
            editor->mode_ = EDITOR_MODE_KANBAN_INSERT;
            return;
        } else if (cp == 'n') {
            host->prompt_new_card(host->ctx, str_view(&columns->items[(size_t)sess->focused_column]));
            return;
        } else if ((cp == 'x' || cp == 'd') && cards->len) {
            editor_kanban_delete_card(editor, host, cards->items[(size_t)sess->focused_row]);
            array_clear(cards);
            editor_kanban_cards_in_column(sess, sess->focused_column, cards);
            sess->focused_row = cards->len == 0 ? 0 : clamp_int(sess->focused_row, 0, (int)cards->len - 1);
        } else if (cp == 'u') {
            host->undo(host->ctx);
            reparse(host, &sess->outline);
        }
        cp = gfx_get_char_pressed();
    }
    if (control_down() && gfx_is_key_pressed(GFX_KEY_R)) {
        host->redo(host->ctx);
        reparse(host, &sess->outline);
    }
}

void editor_kanban_normal_input(EditorState *editor, const EditorOrgHost *host) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    StrList columns = {0};
    editor_kanban_columns(sess, &columns);
    if (columns.len == 0) return;
    sess->focused_column = clamp_int(sess->focused_column, 0, (int)columns.len - 1);
    OrgIntArray cards = {0};
    editor_kanban_cards_in_column(sess, sess->focused_column, &cards);
    sess->focused_row = cards.len == 0 ? 0 : clamp_int(sess->focused_row, 0, (int)cards.len - 1);
    kanban_normal_keys(editor, host, sess, &columns, &cards);
    array_free(&cards);
    strlist_free(&columns);
}

typedef enum InsertResult { INSERT_STAY, INSERT_CANCEL, INSERT_COMMIT } InsertResult;

// The shared single-line title editor of KanbanInsert and GanttInsert.
static InsertResult title_edit_input(bool *editing, Str *buffer, int *cursor) {
    bool escape = false, enter = false, backspace = false, del = false;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (key == GFX_KEY_ESCAPE) escape = true;
        else if (key == GFX_KEY_ENTER) enter = true;
        else if (key == GFX_KEY_BACKSPACE) backspace = true;
        else if (key == GFX_KEY_DELETE) del = true;
    }
    if (escape) {
        *editing = false;
        return INSERT_CANCEL;
    }
    if (enter) {
        *editing = false;
        return INSERT_COMMIT;
    }

    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (cp >= 32 && cp <= 126) {
            char ch = (char)cp;
            str_insert(buffer, (size_t)*cursor, sv_make(&ch, 1));
            (*cursor)++;
        }
        cp = gfx_get_char_pressed();
    }
    if (backspace || gfx_is_key_pressed_repeat(GFX_KEY_BACKSPACE)) {
        if (*cursor > 0) {
            str_erase(buffer, (size_t)*cursor - 1, 1);
            (*cursor)--;
        }
    }
    if (del || gfx_is_key_pressed_repeat(GFX_KEY_DELETE)) {
        if (*cursor < (int)buffer->len) str_erase(buffer, (size_t)*cursor, 1);
    }
    if (gfx_is_key_pressed(GFX_KEY_LEFT) || gfx_is_key_pressed_repeat(GFX_KEY_LEFT)) *cursor = max_int(0, *cursor - 1);
    if (gfx_is_key_pressed(GFX_KEY_RIGHT) || gfx_is_key_pressed_repeat(GFX_KEY_RIGHT)) {
        *cursor = min_int((int)buffer->len, *cursor + 1);
    }
    return INSERT_STAY;
}

void editor_kanban_insert_input(EditorState *editor, const EditorOrgHost *host) {
    KanbanSession *sess = editor_kanban_find(editor, host->buffer_id);
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    InsertResult r = title_edit_input(&sess->editing, &sess->edit_buffer, &sess->edit_cursor);
    if (r == INSERT_STAY) return;
    editor->mode_ = EDITOR_MODE_KANBAN_NORMAL;
    if (r == INSERT_COMMIT && sess->editing_headline_index >= 0) {
        Str title = str_from(str_view(&sess->edit_buffer));
        editor_kanban_rename_card(editor, host, sess->editing_headline_index, str_view(&title));
        str_free(&title);
    }
}

void editor_gantt_insert_input(EditorState *editor, const EditorOrgHost *host) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    InsertResult r = title_edit_input(&sess->editing, &sess->edit_buffer, &sess->edit_cursor);
    if (r == INSERT_STAY) return;
    editor->mode_ = EDITOR_MODE_GANTT_NORMAL;
    if (r == INSERT_COMMIT && sess->editing_headline_index >= 0) {
        Str title = str_from(str_view(&sess->edit_buffer));
        editor_gantt_rename_headline(editor, host, sess->editing_headline_index, str_view(&title));
        str_free(&title);
    }
}

static bool has_children(const GanttSession *sess, int index) {
    for (size_t i = 0; i < sess->outline.headlines.len; i++)
        if (sess->outline.headlines.items[i].parent_index == index) return true;
    return false;
}

static void toggle_fold(GanttSession *sess, int index) {
    if (!has_children(sess, index)) return;
    if (!editor_org_intset_remove(&sess->collapsed_headlines, index)) editor_org_intset_add(&sess->collapsed_headlines, index);
}

static int headline_level(const GanttSession *sess, int index) { return sess->outline.headlines.items[(size_t)index].level; }

// The `z` fold commands: za/zA toggle, zc close, zo open, zM/zR all,
// zm/zr one level.
static void gantt_fold_command(GanttSession *sess, int cp, const OrgIntArray *rows) {
    int n = (int)sess->outline.headlines.len;
    int focused = rows->len == 0 ? -1 : rows->items[(size_t)sess->focused_row];
    if ((cp == 'a' || cp == 'A') && focused >= 0) {
        toggle_fold(sess, focused);
    } else if (cp == 'c' && focused >= 0) {
        if (has_children(sess, focused)) editor_org_intset_add(&sess->collapsed_headlines, focused);
    } else if (cp == 'o' && focused >= 0) {
        editor_org_intset_remove(&sess->collapsed_headlines, focused);
    } else if (cp == 'M') {
        for (int i = 0; i < n; ++i)
            if (has_children(sess, i)) editor_org_intset_add(&sess->collapsed_headlines, i);
    } else if (cp == 'R') {
        editor_org_intset_clear(&sess->collapsed_headlines);
    } else if (cp == 'm') {
        int level = INT_MAX;
        for (int i = 0; i < n; ++i)
            if (has_children(sess, i) && !editor_org_intset_has(&sess->collapsed_headlines, i))
                level = min_int(level, headline_level(sess, i));
        if (level != INT_MAX) {
            for (int i = 0; i < n; ++i)
                if (has_children(sess, i) && headline_level(sess, i) == level) editor_org_intset_add(&sess->collapsed_headlines, i);
        }
    } else if (cp == 'r') {
        EditorOrgIntSet *set = &sess->collapsed_headlines;
        int level = INT_MAX;
        for (size_t i = 0; i < set->len; i++) level = min_int(level, headline_level(sess, set->items[i]));
        if (level != INT_MAX) {
            size_t kept = 0;
            for (size_t i = 0; i < set->len; i++)
                if (headline_level(sess, set->items[i]) != level) set->items[kept++] = set->items[i];
            set->len = kept;
        }
    }
}

// `f`: fits every scheduled headline into the visible timeline.
static void gantt_fit(EditorState *editor, GanttSession *sess) {
    long long first = 0, last = 0;
    bool have_dates = false;
    for (size_t i = 0; i < sess->outline.headlines.len; i++) {
        const OrgDocHeadline *h = &sess->outline.headlines.items[i];
        if (!h->scheduled.present) continue;
        long long start = org_day_number(h->scheduled.year, h->scheduled.month, h->scheduled.day);
        long long end = h->deadline.present ? org_day_number(h->deadline.year, h->deadline.month, h->deadline.day) : start;
        if (!have_dates) {
            first = start;
            last = end;
            have_dates = true;
        } else {
            if (start < first) first = start;
            if (last < end) last = end;
        }
    }
    if (have_dates && sess->content_w > sess->label_col_w) {
        sess->anchor_day = first - 2;
        long long span = last - first + 5;
        if (span < 1) span = 1;
        sess->pixels_per_day = clamp_float((sess->content_w - sess->label_col_w) / (float)span, 2.0f, 400.0f);
        set_status(editor, "Gantt: fit schedule");
    }
}

static void gantt_normal_keys(EditorState *editor, const EditorOrgHost *host, GanttSession *sess, const OrgIntArray *rows) {
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) {
        if (rows->len) sess->focused_row = min_int((int)rows->len - 1, sess->focused_row + 1);
    }
    if (held(GFX_KEY_K) || held(GFX_KEY_UP)) sess->focused_row = max_int(0, sess->focused_row - 1);
    if (held(GFX_KEY_H) || held(GFX_KEY_LEFT)) sess->anchor_day -= 1;
    if (held(GFX_KEY_L) || held(GFX_KEY_RIGHT)) sess->anchor_day += 1;

    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (sess->pending_fold_command) {
            sess->pending_fold_command = false;
            gantt_fold_command(sess, cp, rows);
        } else if (cp == 'z') {
            sess->pending_fold_command = true;
        } else if (cp == ':') {
            host->enter_command(host->ctx);
            return;
        } else if (cp == host->leader && host->which_key_bound) {
            host->trigger_which_key(host->ctx);
            return;
        } else if (cp == '+' || cp == '=') {
            sess->pixels_per_day = clamp_float(sess->pixels_per_day * 1.25f, 2.0f, 400.0f);
        } else if (cp == '-' || cp == '_') {
            sess->pixels_per_day = clamp_float(sess->pixels_per_day / 1.25f, 2.0f, 400.0f);
        } else if (cp == 'f') {
            gantt_fit(editor, sess);
        } else if (cp == ' ' && rows->len) {
            toggle_fold(sess, rows->items[(size_t)sess->focused_row]);
        } else if (cp == 'p' && rows->len) {
            int hi = rows->items[(size_t)sess->focused_row];
            char current[16];
            snprintf(current, sizeof current, "%d", sess->outline.headlines.items[(size_t)hi].progress);
            host->prompt_progress(host->ctx, hi, sv_from_cstr(current));
            return;
        } else if (cp == 't') {
            switch (sess->ruler_scale) {
                case EDITOR_GANTT_DAYS:
                    sess->ruler_scale = EDITOR_GANTT_MONTHS;
                    set_status(editor, "Gantt scale: months");
                    break;
                case EDITOR_GANTT_MONTHS:
                    sess->ruler_scale = EDITOR_GANTT_YEARS;
                    set_status(editor, "Gantt scale: years");
                    break;
                case EDITOR_GANTT_YEARS:
                    sess->ruler_scale = EDITOR_GANTT_DAYS;
                    set_status(editor, "Gantt scale: days");
                    break;
            }
        } else if (cp == 'i' && rows->len) {
            editor_gantt_begin_rename(editor, host, rows->items[(size_t)sess->focused_row]);
            return;
        } else if (cp == 'u') {
            host->undo(host->ctx);
            reparse(host, &sess->outline);
        }
        cp = gfx_get_char_pressed();
    }
    if (control_down() && gfx_is_key_pressed(GFX_KEY_R)) {
        host->redo(host->ctx);
        reparse(host, &sess->outline);
    }
}

void editor_gantt_normal_input(EditorState *editor, const EditorOrgHost *host) {
    GanttSession *sess = editor_gantt_find(editor, host->buffer_id);
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    OrgIntArray rows = {0};
    editor_gantt_rows(sess, &rows);
    if (rows.len) sess->focused_row = clamp_int(sess->focused_row, 0, (int)rows.len - 1);
    gantt_normal_keys(editor, host, sess, &rows);
    array_free(&rows);
}
