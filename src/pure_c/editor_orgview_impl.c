#include "editor.h"
#include "editor_orgview.h"
#include "base/mem.h"
#include <stdlib.h>

const KanbanSession *ed_get_kanban(EditorState *e, int buffer_id) {
    return editor_kanban_find(e, buffer_id);
}

KanbanSession *ed_get_kanban_mutable(EditorState *e, int buffer_id) {
    return editor_kanban_find(e, buffer_id);
}

const GanttSession *ed_get_gantt(EditorState *e, int buffer_id) {
    return editor_gantt_find(e, buffer_id);
}

GanttSession *ed_get_gantt_mutable(EditorState *e, int buffer_id) {
    return editor_gantt_find(e, buffer_id);
}

static const StrList *host_lines(void *ctx) { return &ed_buf(ctx)->lines; }
static void host_replace(void *ctx, int start, int end, const StrList *with) {
    ed_replace_lines_for_lua(ctx, start, end, with);
}
static void host_move(void *ctx, int start, int end, int dest) { ed_ex_move_or_copy(ctx, start, end, dest, false); }
static void host_undo(void *ctx) { ed_undo(ctx); }
static void host_redo(void *ctx) { ed_redo(ctx); }
static void host_command(void *ctx) { ed_enter_command(ctx); }
static void host_which_key(void *ctx) { ed_trigger_which_key(ctx); }
static void host_sync(void *ctx) { ed_sync_mode_to_active_pane_buffer(ctx); }

typedef struct OrgViewPrompt {
    EditorState *editor;
    Str column;
    int index;
} OrgViewPrompt;

static void prompt_free(void *ctx) {
    OrgViewPrompt *p = ctx;
    str_free(&p->column);
    free(p);
}

static void new_card(void *ctx, StrView title) {
    OrgViewPrompt *p = ctx;
    if (title.len) ed_kanban_new_card(p->editor, str_view(&p->column), title);
}

static void host_new_card(void *ctx, StrView column) {
    OrgViewPrompt *p = xcalloc(1, sizeof *p);
    p->editor = ctx;
    p->column = str_from(column);
    ed_begin_prompt_native(ctx, SV_LIT("New card title"), SV_LIT(""),
                           (EditorPromptCallback){new_card, p, prompt_free}, false);
}

static void set_progress(void *ctx, StrView value) {
    OrgViewPrompt *p = ctx;
    Str input = str_from(value);
    char *end;
    long parsed = strtol(str_cstr(&input), &end, 10);
    if (end != str_cstr(&input) && !*end) ed_gantt_set_headline_progress(p->editor, p->index, (int)parsed);
    str_free(&input);
}

static void host_progress(void *ctx, int index, StrView current) {
    OrgViewPrompt *p = xcalloc(1, sizeof *p);
    p->editor = ctx;
    p->index = index;
    ed_begin_prompt_native(ctx, SV_LIT("Progress (0-100)"), current,
                           (EditorPromptCallback){set_progress, p, prompt_free}, false);
}

EditorOrgHost ed_org_view_host(EditorState *e) {
    EditorOrgHost host = {0};
    host.ctx = e;
    host.buffer_id = ed_cur_pane(e)->buffer_id;
    host.is_org_buffer = ed_is_org_buffer(e);
    host.leader = (int)e->leader_key_;
    host.which_key_bound = e->whichkey_bindings_.len != 0;
    host.lines = host_lines;
    host.replace_lines = host_replace;
    host.move_lines = host_move;
    host.undo = host_undo;
    host.redo = host_redo;
    host.enter_command = host_command;
    host.trigger_which_key = host_which_key;
    host.sync_mode = host_sync;
    host.prompt_new_card = host_new_card;
    host.prompt_progress = host_progress;
    return host;
}

bool ed_is_kanban_view_active(EditorState *e, int id) {
    return editor_orgview_mode(e, id) == EDITOR_ORG_VIEW_KANBAN;
}

bool ed_is_gantt_view_active(EditorState *e, int id) {
    return editor_orgview_mode(e, id) == EDITOR_ORG_VIEW_GANTT;
}

StrList ed_kanban_columns(EditorState *e, int id) {
    StrList cols = {0};
    editor_kanban_columns(editor_kanban_find(e, id), &cols);
    return cols;
}

EdIntList ed_kanban_cards_in_column(EditorState *e, int id, int column) {
    OrgIntArray out = {0};
    editor_kanban_cards_in_column(editor_kanban_find(e, id), column, &out);
    return (EdIntList){out.items, out.len, out.cap};
}

EdIntList ed_gantt_rows(EditorState *e, int id) {
    OrgIntArray out = {0};
    editor_gantt_rows(editor_gantt_find(e, id), &out);
    return (EdIntList){out.items, out.len, out.cap};
}

void ed_open_kanban_view(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_orgview_open_kanban(e, &host);
}

void ed_open_gantt_view(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_orgview_open_gantt(e, &host);
}

void ed_close_org_view(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_orgview_close(e, &host);
}

void ed_kanban_set_card_column(EditorState *e, int headline_index, StrView new_keyword) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_set_card_column(e, &host, headline_index, new_keyword);
}

void ed_kanban_move_card_before(EditorState *e, int headline_index, int before_headline_index) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_move_card_before(e, &host, headline_index, before_headline_index);
}

void ed_kanban_rename_card(EditorState *e, int headline_index, StrView new_title) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_rename_card(e, &host, headline_index, new_title);
}

int ed_kanban_new_card(EditorState *e, StrView column_keyword, StrView title) {
    EditorOrgHost host = ed_org_view_host(e);
    return editor_kanban_new_card(e, &host, column_keyword, title);
}

void ed_kanban_begin_rename_new_card(EditorState *e, int headline_index) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_begin_rename_new_card(e, &host, headline_index);
}

void ed_kanban_delete_card(EditorState *e, int headline_index) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_delete_card(e, &host, headline_index);
}

void ed_ensure_org_todo_line(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_ensure_todo_line(e, &host);
}

int ed_kanban_add_column(EditorState *e, StrView name) {
    EditorOrgHost host = ed_org_view_host(e);
    return editor_kanban_add_column(e, &host, name);
}

void ed_kanban_rename_column(EditorState *e, int column_index, StrView new_name) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_rename_column(e, &host, column_index, new_name);
}

void ed_kanban_move_column(EditorState *e, int column_index, int before_column) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_move_column(e, &host, column_index, before_column);
}

void ed_kanban_delete_column(EditorState *e, int column_index) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_delete_column(e, &host, column_index);
}

void ed_gantt_shift_headline(EditorState *e, int headline_index, int delta_days) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_shift_headline(e, &host, headline_index, delta_days);
}

void ed_gantt_set_headline_date(EditorState *e, int headline_index, bool is_deadline, long long new_day) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_set_headline_date(e, &host, headline_index, is_deadline, new_day);
}

void ed_gantt_set_headline_progress(EditorState *e, int headline_index, int progress) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_set_headline_progress(e, &host, headline_index, progress);
}

void ed_handle_kanban_normal_input(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_normal_input(e, &host);
}

void ed_handle_kanban_insert_input(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_kanban_insert_input(e, &host);
}

void ed_handle_gantt_normal_input(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_normal_input(e, &host);
}

void ed_gantt_begin_rename(EditorState *e, int headline_index) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_begin_rename(e, &host, headline_index);
}

void ed_gantt_rename_headline(EditorState *e, int headline_index, StrView new_title) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_rename_headline(e, &host, headline_index, new_title);
}

void ed_handle_gantt_insert_input(EditorState *e) {
    EditorOrgHost host = ed_org_view_host(e);
    editor_gantt_insert_input(e, &host);
}
