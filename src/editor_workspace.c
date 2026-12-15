#include "editor_workspace.h"
#include "base/mem.h"
#include "editor_state.h"
#include "workspace_git.h"

#include <limits.h>

static void write_split(JsonValue *out, const Workspace *workspace, const SplitNode *node,
                        const WorkspaceSessionOps *ops, const void *context) {
    JsonValue *dir = json_object_set(out, SV_LIT("dir"));
    if (node->dir == SPLIT_LEAF) {
        json_set_string(dir, SV_LIT("leaf"));
        ops->pane(context, workspace, &node->pane, json_object_set(out, SV_LIT("pane")));
        return;
    }
    json_set_string(dir, node->dir == SPLIT_HORIZONTAL ? SV_LIT("horizontal") : SV_LIT("vertical"));
    JsonValue *children = json_object_set(out, SV_LIT("children"));
    json_set_array(children);
    for (size_t i = 0; i < node->children.len; ++i) {
        write_split(json_array_push(children), workspace, node->children.items[i], ops, context);
    }
    JsonValue *shares = json_object_set(out, SV_LIT("shares"));
    json_set_array(shares);
    for (size_t i = 0; i < node->shares.len; ++i) {
        json_set_number(json_array_push(shares), (double)node->shares.items[i]);
    }
}

void editor_workspace_session(JsonValue *session, int version, const Project *project,
                              const WorkspaceSessionOps *ops, const void *context) {
    const int active = project->active_workspace;
    const StrView active_name = active >= 0 && (size_t)active < project->workspaces.len
                                    ? str_view(&project->workspaces.items[active].name)
                                    : SV_LIT("main");
    json_set_object(session);
    json_set_number(json_object_set(session, SV_LIT("version")), version);
    json_set_string(json_object_set(session, SV_LIT("root")), str_view(&project->root));
    json_set_string(json_object_set(session, SV_LIT("active_workspace")), active_name);
    JsonValue *workspaces = json_object_set(session, SV_LIT("workspaces"));
    json_set_array(workspaces);

    for (size_t i = 0; i < project->workspaces.len; ++i) {
        const Workspace *ws = &project->workspaces.items[i];
        if (ws->creating) continue;
        JsonValue *workspace = json_array_push(workspaces);
        json_set_string(json_object_set(workspace, SV_LIT("name")), str_view(&ws->name));
        json_set_string(json_object_set(workspace, SV_LIT("root")), str_view(&ws->root));
        json_set_string(json_object_set(workspace, SV_LIT("branch")), str_view(&ws->branch));
        json_set_bool(json_object_set(workspace, SV_LIT("primary")), ws->primary);
        json_set_number(json_object_set(workspace, SV_LIT("active_tab")), ws->active_tab);
        JsonValue *tabs = json_object_set(workspace, SV_LIT("tabs"));
        json_set_array(tabs);
        for (size_t j = 0; j < ws->tabs.len; ++j) {
            const Tab *tab = &ws->tabs.items[j];
            JsonValue *item = json_array_push(tabs);
            json_set_number(json_object_set(item, SV_LIT("active_pane")), tab->active_pane_id);
            JsonValue *root = json_object_set(item, SV_LIT("root"));
            if (tab->root) write_split(root, ws, tab->root, ops, context);
            else json_set_object(root);
        }
        ops->folds(context, ws, json_object_set(workspace, SV_LIT("folds")));
    }
}

bool editor_workspace_owns_buffer(int workspace, bool primary, int buffer_workspace) {
    return workspace == buffer_workspace || (buffer_workspace < 0 && primary);
}

bool editor_workspace_persist_fold(const FoldSpan *fold) {
    return fold->closed || sv_eq_cstr(str_view(&fold->provider), "manual");
}

void editor_workspace_append_fold(JsonValue *ranges, const FoldSpan *fold, StrView head, StrView tail,
                                  StrView before, StrView after) {
    JsonValue *range = json_array_push(ranges);
    json_set_number(json_object_set(range, SV_LIT("start")), fold->start_row);
    json_set_number(json_object_set(range, SV_LIT("end")), fold->end_row);
    json_set_bool(json_object_set(range, SV_LIT("closed")), fold->closed);
    json_set_string(json_object_set(range, SV_LIT("provider")), str_view(&fold->provider));
    if (head.len || tail.len) {
        json_set_string(json_object_set(range, SV_LIT("head")), head);
        json_set_string(json_object_set(range, SV_LIT("tail")), tail);
        json_set_string(json_object_set(range, SV_LIT("before")), before);
        json_set_string(json_object_set(range, SV_LIT("after")), after);
    }
}

void editor_workspace_append_fold_file(JsonValue *files, StrView path, JsonValue *ranges) {
    JsonValue *file = json_array_push(files);
    json_set_string(json_object_set(file, SV_LIT("buffer")), path);
    json_object_append(file, SV_LIT("ranges"), ranges);
}

void editor_workspace_write_pane(JsonValue *out, const Workspace *workspace, const Pane *pane,
                                 int buffer, CursorPos cursor, int scroll,
                                 WorkspaceSessionBufferFn lookup, const void *context) {
    json_set_number(json_object_set(out, SV_LIT("id")), pane->id);
    JsonValue *position = json_object_set(out, SV_LIT("cursor"));
    json_set_number(json_array_push(position), cursor.row);
    json_set_number(json_array_push(position), cursor.col);
    json_set_number(json_object_set(out, SV_LIT("scroll")), scroll);
    WorkspaceSessionBuffer current = lookup(context, workspace, buffer);
    JsonValue *kind = json_object_set(out, SV_LIT("kind"));
    if (current.terminal) {
        json_set_string(kind, SV_LIT("terminal"));
    } else if (current.file) {
        json_set_string(kind, SV_LIT("file"));
        json_set_string(json_object_set(out, SV_LIT("buffer")), str_view(&current.path));
    } else {
        json_set_string(kind, SV_LIT("empty"));
    }
    str_free(&current.path);

    JsonValue *tabs = json_object_set(out, SV_LIT("buffer_tabs"));
    json_set_array(tabs);
    for (size_t i = 0; i < pane->buffer_tabs.len; ++i) {
        const int other = pane->buffer_tabs.items[i];
        if (other == buffer) continue;
        WorkspaceSessionBuffer tab = lookup(context, workspace, other);
        if (!tab.omit_from_tabs && !tab.terminal && tab.file) {
            json_set_string(json_array_push(tabs), str_view(&tab.path));
        }
        str_free(&tab.path);
    }
}

static int read_int(const JsonValue *value, int fallback) {
    if (!value || value->type != JSON_NUMBER ||
        !(value->number > (double)INT_MIN - 1 && value->number < (double)INT_MAX + 1)) {
        return fallback;
    }
    return (int)value->number;
}

static StrView read_string(const JsonValue *object, StrView key, StrView fallback) {
    const JsonValue *value = object ? json_object_get(object, key) : NULL;
    return value && value->type == JSON_STRING ? str_view(&value->string) : fallback;
}

bool editor_workspace_read_fold(const JsonValue *range, WorkspaceSavedFold *fold) {
    if (range->type != JSON_OBJECT) return false;
    const int start = read_int(json_object_get(range, SV_LIT("start")), -1);
    const int end = read_int(json_object_get(range, SV_LIT("end")), -1);
    if (start < 0 || end <= start) return false;
    const JsonValue *closed = json_object_get(range, SV_LIT("closed"));
    *fold = (WorkspaceSavedFold){
        .start = start,
        .end = end,
        .closed = !closed || closed->type != JSON_BOOL || closed->boolean,
        .provider = read_string(range, SV_LIT("provider"), SV_LIT("manual")),
        .head = read_string(range, SV_LIT("head"), SV_LIT("")),
        .tail = read_string(range, SV_LIT("tail"), SV_LIT("")),
        .before = read_string(range, SV_LIT("before"), SV_LIT("")),
        .after = read_string(range, SV_LIT("after"), SV_LIT("")),
    };
    return true;
}

static size_t array_length(const JsonValue *value) {
    return value && value->type == JSON_ARRAY ? value->len : 0;
}

static void read_pane(const JsonValue *value, Pane *pane, const WorkspaceRestoreOps *ops, void *context) {
    const JsonValue empty = {0};
    if (!value) value = &empty;
    WorkspaceSavedPane saved = {
        .id = read_int(json_object_get(value, SV_LIT("id")), -1),
        .kind = read_string(value, SV_LIT("kind"), SV_LIT("empty")),
        .file = read_string(value, SV_LIT("buffer"), SV_LIT("")),
        .scroll = read_int(json_object_get(value, SV_LIT("scroll")), 0),
    };
    const JsonValue *cursor = json_object_get(value, SV_LIT("cursor"));
    if (array_length(cursor) == 2) {
        saved.cursor.row = read_int(&cursor->items[0], 0);
        saved.cursor.col = read_int(&cursor->items[1], 0);
    }

    ARRAY(StrView) tabs = ARRAY_INIT;
    const JsonValue *stored_tabs = json_object_get(value, SV_LIT("buffer_tabs"));
    for (size_t i = 0; i < array_length(stored_tabs); ++i) {
        const JsonValue *tab = &stored_tabs->items[i];
        if (tab->type == JSON_STRING && tab->string.len) array_push(&tabs, str_view(&tab->string));
    }
    saved.tabs = tabs.items;
    saved.tab_count = tabs.len;
    ops->restore_pane(context, pane, &saved);
    array_free(&tabs);
}

SplitNode *editor_workspace_read_split(const JsonValue *node, const WorkspaceRestoreOps *ops, void *context) {
    SplitNode *out = ops->new_split(context);
    const StrView dir = read_string(node, SV_LIT("dir"), SV_LIT(""));
    if (sv_eq_cstr(dir, "leaf")) {
        out->dir = SPLIT_LEAF;
        read_pane(json_object_get(node, SV_LIT("pane")), &out->pane, ops, context);
        return out;
    }
    out->dir = sv_eq_cstr(dir, "horizontal") ? SPLIT_HORIZONTAL : SPLIT_VERTICAL;
    const JsonValue *children = json_object_get(node, SV_LIT("children"));
    for (size_t i = 0; i < array_length(children); ++i) {
        SplitNode *child = editor_workspace_read_split(&children->items[i], ops, context);
        array_push(&out->children, child);
    }
    // A shares array only applies when its entries correspond to all children.
    const JsonValue *shares = json_object_get(node, SV_LIT("shares"));
    const size_t count = array_length(shares);
    if (count == out->children.len) {
        for (size_t i = 0; i < count; ++i) {
            const JsonValue *share = &shares->items[i];
            array_push(&out->shares, share->type == JSON_NUMBER ? (float)share->number : 0.0f);
        }
    }
    return out;
}

void editor_workspace_scan_files(const JsonValue *node, void (*visit)(void *context, StrView path), void *context) {
    if (sv_eq_cstr(read_string(node, SV_LIT("dir"), SV_LIT("")), "leaf")) {
        const JsonValue *pane = json_object_get(node, SV_LIT("pane"));
        if (sv_eq_cstr(read_string(pane, SV_LIT("kind"), SV_LIT("")), "file")) {
            visit(context, read_string(pane, SV_LIT("buffer"), SV_LIT("")));
        }
        return;
    }
    const JsonValue *children = json_object_get(node, SV_LIT("children"));
    for (size_t i = 0; i < array_length(children); ++i) {
        editor_workspace_scan_files(&children->items[i], visit, context);
    }
}

void editor_workspace_fold_file_free(WorkspaceFoldFile *file) {
    str_free(&file->root);
    folds_list_free(&file->folds);
    for (size_t i = 0; i < file->anchors.len; ++i) fold_anchor_free(&file->anchors.items[i]);
    array_free(&file->anchors);
}

static FoldSpan *find_fold(FoldList *folds, int start, int end, StrView provider) {
    FoldSpan *match = NULL;
    for (size_t i = 0; i < folds->len; ++i) {
        FoldSpan *fold = &folds->items[i];
        if (fold->start_row == start && fold->end_row == end && sv_eq(str_view(&fold->provider), provider)) {
            match = fold;
        }
    }
    return match;
}

void editor_workspace_fold_file_read(WorkspaceFoldFile *file, StrView root, const JsonValue *ranges) {
    str_set(&file->root, root);
    for (size_t i = 0; i < array_length(ranges); ++i) {
        WorkspaceSavedFold fold;
        if (!editor_workspace_read_fold(&ranges->items[i], &fold)) continue;
        if (find_fold(&file->folds, fold.start, fold.end, fold.provider)) continue;
        folds_list_push(&file->folds, fold.start, fold.end, fold.closed, fold.provider);
        FoldAnchorC anchor = {str_from(fold.head), str_from(fold.tail), str_from(fold.before), str_from(fold.after)};
        array_push(&file->anchors, anchor);
    }
}

static StrView *line_views(const StrList *lines) {
    StrView *views = xcalloc(lines->len, sizeof(*views));
    for (size_t i = 0; i < lines->len; ++i) views[i] = str_view(&lines->items[i]);
    return views;
}

void editor_workspace_fold_file_capture(WorkspaceFoldFile *file, StrView root, const FoldSpan *folds,
                                        size_t count, const StrList *lines) {
    editor_workspace_fold_file_free(file);
    str_set(&file->root, root);
    StrView *views = line_views(lines);
    for (size_t i = 0; i < count; ++i) {
        const FoldSpan *fold = &folds[i];
        folds_list_push(&file->folds, fold->start_row, fold->end_row, fold->closed, str_view(&fold->provider));
        FoldAnchorC anchor = fold_anchor_for(views, lines->len, fold->start_row, fold->end_row);
        array_push(&file->anchors, anchor);
    }
    free(views);
}

void editor_workspace_fold_file_write(const WorkspaceFoldFile *file, JsonValue *ranges) {
    for (size_t i = 0; i < file->folds.len; ++i) {
        const FoldSpan *fold = &file->folds.items[i];
        if (!editor_workspace_persist_fold(fold)) continue;
        const FoldAnchorC *anchor = &file->anchors.items[i];
        editor_workspace_append_fold(ranges, fold, str_view(&anchor->head), str_view(&anchor->tail),
                                     str_view(&anchor->before), str_view(&anchor->after));
    }
}

int editor_workspace_fold_file_apply(const WorkspaceFoldFile *file, FoldList *folds, const StrList *lines) {
    StrView *views = line_views(lines);
    RefoundFoldC *refound = folds_refind_by_anchors(file->folds.items, file->folds.len, file->anchors.items,
                                                   file->anchors.len, views, lines->len);
    free(views);
    int dropped = 0;
    for (size_t i = 0; i < file->folds.len; ++i) {
        const FoldSpan *fold = &file->folds.items[i];
        int start = fold->start_row, end = fold->end_row;
        if (fold_anchor_usable(str_view(&file->anchors.items[i].head))) {
            if (!refound[i].found) {
                ++dropped;
                continue;
            }
            start = refound[i].start_row;
            end = refound[i].end_row;
        }
        if (start < 0 || end <= start || (size_t)end >= lines->len) continue;
        const StrView provider = str_view(&fold->provider);
        FoldSpan *existing = find_fold(folds, start, end, provider);
        if (existing) existing->closed = fold->closed;
        else folds_list_push(folds, start, end, fold->closed, provider);
    }
    free(refound);
    return dropped;
}

int editor_workspace_project_index(const EditorState *state, int id) {
    for (size_t i = 0; i < state->projects_.len; ++i) {
        if (state->projects_.items[i].id == id) return (int)i;
    }
    return -1;
}

bool editor_workspace_indices(const EditorState *state, int id, size_t *project, size_t *workspace) {
    for (size_t i = 0; i < state->projects_.len; ++i) {
        const Project *p = &state->projects_.items[i];
        for (size_t j = 0; j < p->workspaces.len; ++j) {
            if (p->workspaces.items[j].id == id) {
                *project = i;
                *workspace = j;
                return true;
            }
        }
    }
    return false;
}

WorkspaceActivation editor_workspace_activate(EditorState *state, int id, Workspace **workspace) {
    size_t pi, wi;
    if (!editor_workspace_indices(state, id, &pi, &wi)) return WORKSPACE_NOT_FOUND;
    Project *project = &state->projects_.items[pi];
    *workspace = &project->workspaces.items[wi];
    if ((*workspace)->creating) return WORKSPACE_CREATING;
    if (state->active_project_ == (int)pi && project->active_workspace == (int)wi) {
        return WORKSPACE_ALREADY_ACTIVE;
    }
    state->active_project_ = (int)pi;
    project->active_workspace = (int)wi;
    return WORKSPACE_ACTIVATED;
}

WorkspaceActivation editor_workspace_activate_project(EditorState *state, int id, Project **project) {
    const int index = editor_workspace_project_index(state, id);
    if (index < 0) return WORKSPACE_NOT_FOUND;
    *project = &state->projects_.items[index];
    if (state->active_project_ == index) return WORKSPACE_ALREADY_ACTIVE;
    state->active_project_ = index;
    if ((*project)->active_workspace < 0 || (size_t)(*project)->active_workspace >= (*project)->workspaces.len) {
        (*project)->active_workspace = 0;
    }
    return WORKSPACE_ACTIVATED;
}

int editor_workspace_neighbor_id(const Project *project, bool forward) {
    const size_t count = project->workspaces.len;
    size_t index = (size_t)project->active_workspace;
    for (size_t step = 1; step < count; ++step) {
        index = forward ? (index + 1) % count : (index + count - 1) % count;
        const Workspace *workspace = &project->workspaces.items[index];
        if (!workspace->creating) return workspace->id;
    }
    return -1;
}

int editor_workspace_neighbor_project_id(const EditorState *state, bool forward) {
    const size_t count = state->projects_.len;
    if (count <= 1) return -1;
    const size_t index = (size_t)state->active_project_;
    return state->projects_.items[forward ? (index + 1) % count : (index + count - 1) % count].id;
}

const Workspace *editor_workspace_find_name(const Project *project, StrView name) {
    for (size_t i = 0; i < project->workspaces.len; ++i) {
        if (sv_eq(str_view(&project->workspaces.items[i].name), name)) return &project->workspaces.items[i];
    }
    return NULL;
}

WorkspaceMutation editor_workspace_check_mutation(EditorState *state, int id, bool deleting, bool force,
    bool (*modified)(const void *context, int id), const void *context, Workspace **workspace) {
    size_t pi, wi;
    if (!editor_workspace_indices(state, id, &pi, &wi)) return WORKSPACE_MUTATION_MISSING;
    *workspace = &state->projects_.items[pi].workspaces.items[wi];
    if (deleting && (*workspace)->primary) return WORKSPACE_MUTATION_PRIMARY;
    if ((*workspace)->creating) return WORKSPACE_MUTATION_CREATING;
    if (!force && modified(context, id)) return WORKSPACE_MUTATION_MODIFIED;
    return WORKSPACE_MUTATION_OK;
}

WorkspaceMutation editor_workspace_rename(EditorState *state, int id, StrView name) {
    size_t pi, wi;
    if (!editor_workspace_indices(state, id, &pi, &wi)) return WORKSPACE_MUTATION_MISSING;
    if (!workspace_valid_name(name)) return WORKSPACE_MUTATION_INVALID_NAME;
    Workspace *workspace = &state->projects_.items[pi].workspaces.items[wi];
    const Workspace *other = editor_workspace_find_name(&state->projects_.items[state->active_project_], name);
    if (other && other != workspace) return WORKSPACE_MUTATION_DUPLICATE_NAME;
    str_set(&workspace->name, name);
    ++state->workspace_change_epoch_;
    return WORKSPACE_MUTATION_OK;
}

static void adjust_active_index(int *active, size_t removed, size_t count) {
    if (*active > (int)removed) --*active;
    else if (*active >= (int)count) *active = (int)count - 1;
}

bool editor_workspace_delete_at(EditorState *state, int id) {
    size_t pi, wi;
    if (!editor_workspace_indices(state, id, &pi, &wi)) return false;
    Project *project = &state->projects_.items[pi];
    const bool was_active = state->active_project_ == (int)pi && project->active_workspace == (int)wi;
    editor_workspace_free(&project->workspaces.items[wi]);
    array_remove(&project->workspaces, wi);
    adjust_active_index(&project->active_workspace, wi, project->workspaces.len);
    if (!was_active) ++state->workspace_change_epoch_;
    return was_active;
}

bool editor_workspace_reset_layout(EditorState *state, int id, Tab *tab) {
    size_t pi, wi;
    if (!editor_workspace_indices(state, id, &pi, &wi)) return false;
    Project *project = &state->projects_.items[pi];
    Workspace *workspace = &project->workspaces.items[wi];
    for (size_t i = 0; i < workspace->tabs.len; ++i) editor_tab_free(&workspace->tabs.items[i]);
    array_clear(&workspace->tabs);
    editor_workspace_insert_tab(workspace, 0, tab);
    workspace->active_tab = 0;
    workspace->layout_restored = false;
    const bool was_active = state->active_project_ == (int)pi && project->active_workspace == (int)wi;
    if (!was_active) ++state->workspace_change_epoch_;
    return was_active;
}

bool editor_workspace_close_project(EditorState *state, int id) {
    const int index = editor_workspace_project_index(state, id);
    if (index < 0) return false;
    const bool was_active = state->active_project_ == index;
    editor_project_free(&state->projects_.items[index]);
    array_remove(&state->projects_, (size_t)index);
    adjust_active_index(&state->active_project_, (size_t)index, state->projects_.len);
    if (!was_active) ++state->workspace_change_epoch_;
    return was_active;
}

static void worktree_command(StrList *args, const char *command) {
    strlist_push_cstr(args, "git");
    strlist_push_cstr(args, "worktree");
    strlist_push_cstr(args, command);
}

void editor_workspace_worktree_add_args(StrList *args, StrView path, StrView branch, bool attach_existing) {
    worktree_command(args, "add");
    if (!attach_existing) {
        strlist_push_cstr(args, "-b");
        strlist_push(args, branch);
    }
    strlist_push(args, path);
    if (attach_existing) strlist_push(args, branch);
    else strlist_push_cstr(args, "HEAD");
}

void editor_workspace_worktree_remove_args(StrList *args, StrView path, bool force) {
    worktree_command(args, "remove");
    if (force) strlist_push_cstr(args, "--force");
    strlist_push(args, path);
}

bool editor_workspace_detect_git(Project *project, int code, StrView output) {
    project->is_git = code == 0 && output.len != 0;
    str_set(&project->git_toplevel, project->is_git ? output : SV_LIT(""));
    return project->is_git;
}

bool editor_workspace_finish_add(Workspace *workspace, int code, StrView path, StrView branch) {
    workspace->creating = false;
    if (code != 0) return false;
    str_set(&workspace->root, path);
    str_set(&workspace->branch, branch);
    return true;
}

Str editor_workspace_worktree_error(StrView error, int code, StrView name, bool adding) {
    Str message = str_from(sv_trim(error));
    if (!message.len) str_appendf(&message, "git worktree %s exited %d", adding ? "add" : "remove", code);
    if (adding && sv_find(str_view(&message), SV_LIT("already exists"), 0) != SV_NPOS) {
        str_append_cstr(&message, " (use :wsnew! ");
        str_append(&message, name);
        str_append_cstr(&message, " to attach to the existing branch)");
    }
    return message;
}

bool editor_workspace_worktree_needs_force(StrView error, bool force) {
    return !force && (sv_find(error, SV_LIT("use --force"), 0) != SV_NPOS ||
                      sv_find(error, SV_LIT("modified or untracked"), 0) != SV_NPOS);
}

static Workspace *workspace_by_root(Project *project, StrView root) {
    for (size_t i = 0; i < project->workspaces.len; ++i) {
        Workspace *workspace = &project->workspaces.items[i];
        if (sv_eq(str_view(&workspace->root), root)) return workspace;
    }
    return NULL;
}

static Str resolved_worktree_path(const WorkspaceDiscoveryOps *ops, StrView original) {
    Str path = ops->path(original, WORKSPACE_PATH_CANONICAL);
    if (!path.len) str_set(&path, original);
    return path;
}

static Str discovered_branch(const WorkspaceWorktree *entry) {
    if (entry->branch.len) return str_from(str_view(&entry->branch));
    Str branch = STR_INIT;
    if (entry->head.len) {
        str_push(&branch, '(');
        str_append_n(&branch, entry->head.ptr, entry->head.len < 7 ? entry->head.len : 7);
        str_push(&branch, ')');
    }
    return branch;
}

void editor_workspace_discover(EditorState *state, Project *project, StrView text, StrView override_dir,
                               const WorkspaceDiscoveryOps *ops, void *context) {
    WorkspaceWorktrees entries = {0};
    workspace_parse_worktree_list(text, &entries);
    if (entries.len && !entries.items[0].bare) {
        Str canonical = resolved_worktree_path(ops, str_view(&entries.items[0].path));
        str_free(&project->git_toplevel);
        project->git_toplevel = canonical;
    }
    Str derived = workspace_derive_worktree_dir(str_view(&project->root), SV_LIT("x"), override_dir);
    Str base = ops->path(str_view(&derived), WORKSPACE_PATH_PARENT);
    str_free(&derived);
    bool changed = false;
    for (size_t i = 0; i < entries.len; ++i) {
        const WorkspaceWorktree *entry = &entries.items[i];
        if (entry->bare || entry->prunable) continue;
        Str path = resolved_worktree_path(ops, str_view(&entry->path));
        Str branch = discovered_branch(entry);
        Workspace *workspace = workspace_by_root(project, str_view(&path));
        if (workspace) {
            if (!sv_eq(str_view(&workspace->branch), str_view(&branch))) {
                str_set(&workspace->branch, str_view(&branch));
                changed = true;
            }
        } else {
            Str parent = ops->path(str_view(&path), WORKSPACE_PATH_PARENT);
            if (sv_eq(str_view(&parent), str_view(&base))) {
                Str name = ops->path(str_view(&path), WORKSPACE_PATH_BASENAME);
                if (workspace_valid_name(str_view(&name)) && !editor_workspace_find_name(project, str_view(&name)) &&
                    ops->create(context, project, str_view(&name), str_view(&path), str_view(&branch)) >= 0) {
                    changed = true;
                }
                str_free(&name);
            }
            str_free(&parent);
        }
        str_free(&path);
        str_free(&branch);
    }
    str_free(&base);
    workspace_worktrees_free(&entries);
    if (changed) ++state->workspace_change_epoch_;
}

WorkspaceAdoptResult editor_workspace_adopt(Project *project, StrView text, StrView request,
    const WorkspaceDiscoveryOps *ops, void *context, Str *path, Str *name, int *id) {
    WorkspaceWorktrees entries = {0};
    workspace_parse_worktree_list(text, &entries);
    Str want = ops->path(request, WORKSPACE_PATH_CANONICAL);
    WorkspaceAdoptResult result = WORKSPACE_ADOPT_UNMATCHED;
    for (size_t i = 0; i < entries.len; ++i) {
        const WorkspaceWorktree *entry = &entries.items[i];
        if (entry->bare || entry->prunable) continue;
        Str candidate = resolved_worktree_path(ops, str_view(&entry->path));
        Str base = ops->path(str_view(&candidate), WORKSPACE_PATH_BASENAME);
        const StrView branch = str_view(&entry->branch);
        const bool matches = sv_eq(str_view(&candidate), str_view(&want)) || sv_eq(branch, request) ||
                             sv_eq(str_view(&base), request);
        if (matches) {
            str_set(path, str_view(&candidate));
            const Workspace *workspace = workspace_by_root(project, str_view(path));
            if (workspace) {
                str_set(name, str_view(&workspace->name));
                result = WORKSPACE_ADOPT_EXISTS;
            } else {
                StrView selected = branch.len ? branch : str_view(&base);
                if (!workspace_valid_name(selected) || editor_workspace_find_name(project, selected)) {
                    selected = str_view(&base);
                }
                if (!workspace_valid_name(selected) || editor_workspace_find_name(project, selected)) {
                    result = WORKSPACE_ADOPT_INVALID_NAME;
                } else {
                    str_set(name, selected);
                    *id = ops->create(context, project, selected, str_view(path), branch);
                    result = *id >= 0 ? WORKSPACE_ADOPT_CREATED : WORKSPACE_ADOPT_CREATE_FAILED;
                }
            }
        }
        str_free(&candidate);
        str_free(&base);
        if (matches) break;
    }
    str_free(&want);
    workspace_worktrees_free(&entries);
    return result;
}

int editor_workspace_load_project(EditorState *state, StrView root, StrView name, bool *restored,
                                 const WorkspaceProjectOps *ops, void *context) {
    if (restored) *restored = false;
    for (size_t i = 0; i < state->projects_.len; ++i) {
        const Project *project = &state->projects_.items[i];
        if (!sv_eq(str_view(&project->root), root)) continue;
        const int id = project->id;
        const bool pristine = ops->pristine(context, project);
        if (restored) *restored = !pristine;
        ops->switch_to(context, id);
        if (pristine && state->restore_workspaces_ && state->session_enabled_) {
            ops->restore(context, id, state->restore_layouts_);
        }
        return id;
    }

    Project project;
    editor_project_init(&project);
    project.id = state->next_project_id_++;
    const int id = project.id;
    str_set(&project.root, root);
    str_set(&project.name, name);
    Workspace primary;
    editor_workspace_init(&primary);
    ops->make_primary(context, &primary, root);
    primary.primary = true;
    editor_project_add_workspace(&project, &primary);
    editor_layout_add_project(state, &project);
    state->active_project_ = (int)state->projects_.len - 1;
    ops->activate(context);
    if (state->restore_workspaces_ && state->session_enabled_) ops->restore(context, id, state->restore_layouts_);
    ops->detect_git(context, id);
    return id;
}

WorkspaceProjectCloseResult editor_workspace_check_project_close(const EditorState *state, int id,
    bool force, bool (*modified)(const void *context, int id), const void *context,
    const Project **project, const Workspace **workspace) {
    if (state->projects_.len <= 1) return WORKSPACE_PROJECT_CLOSE_LAST;
    const int index = editor_workspace_project_index(state, id);
    if (index < 0) return WORKSPACE_PROJECT_CLOSE_MISSING;
    *project = &state->projects_.items[index];
    const LayoutWorkspaces *workspaces = &(*project)->workspaces;
    if (!force) {
        for (size_t i = 0; i < workspaces->len; ++i) {
            if (modified(context, workspaces->items[i].id)) {
                *workspace = &workspaces->items[i];
                return WORKSPACE_PROJECT_CLOSE_MODIFIED;
            }
        }
    }
    for (size_t i = 0; i < workspaces->len; ++i) {
        if (workspaces->items[i].creating) {
            *workspace = &workspaces->items[i];
            return WORKSPACE_PROJECT_CLOSE_CREATING;
        }
    }
    return WORKSPACE_PROJECT_CLOSE_OK;
}

void editor_workspace_collect_vanished(const Project *project, bool (*is_directory)(StrView path), WorkspaceIds *out) {
    for (size_t i = 0; i < project->workspaces.len; ++i) {
        const Workspace *workspace = &project->workspaces.items[i];
        if (!workspace->primary && !workspace->creating && !is_directory(str_view(&workspace->root))) {
            array_push(out, workspace->id);
        }
    }
}

static void activate_project(EditorState *state, int project_id) {
    const int index = editor_workspace_project_index(state, project_id);
    if (index >= 0) state->active_project_ = index;
}

WorkspaceRestoreSummary editor_workspace_restore_project(EditorState *state, Project *project,
    const JsonValue *session, bool keep_primary_tabs, bool restore_layouts,
    const WorkspaceProjectRestoreOps *ops, void *context) {
    const int project_id = project->id;
    const JsonValue *workspaces = json_object_get(session, SV_LIT("workspaces"));
    for (size_t i = 0; i < array_length(workspaces); ++i) {
        const JsonValue *saved = &workspaces->items[i];
        if (saved->type == JSON_OBJECT) ops->folds(context, saved, read_string(saved, SV_LIT("root"), SV_LIT("")));
    }
    const int saved_project = state->active_project_;
    activate_project(state, project_id);
    WorkspaceRestoreSummary summary = {0};
    for (size_t i = 0; i < array_length(workspaces); ++i) {
        const JsonValue *saved = &workspaces->items[i];
        if (saved->type != JSON_OBJECT) continue;
        const StrView name = read_string(saved, SV_LIT("name"), SV_LIT(""));
        const StrView root = read_string(saved, SV_LIT("root"), SV_LIT(""));
        const StrView branch = read_string(saved, SV_LIT("branch"), SV_LIT(""));
        const JsonValue *primary = json_object_get(saved, SV_LIT("primary"));
        Workspace *target = NULL;
        if (primary && primary->type == JSON_BOOL && primary->boolean) {
            for (size_t j = 0; j < project->workspaces.len; ++j) {
                if (project->workspaces.items[j].primary) target = &project->workspaces.items[j];
            }
            if (target && branch.len && !target->branch.len) str_set(&target->branch, branch);
            if (keep_primary_tabs) {
                ops->folds(context, saved, !root.len && target ? str_view(&target->root) : root);
                continue;
            }
        } else {
            if (!root.len || !workspace_valid_name(name)) continue;
            if (!ops->is_directory(context, root)) {
                ++summary.pruned;
                continue;
            }
            for (size_t j = 0; j < project->workspaces.len; ++j) {
                Workspace *candidate = &project->workspaces.items[j];
                if (sv_eq(str_view(&candidate->root), root) || sv_eq(str_view(&candidate->name), name)) {
                    target = candidate;
                }
            }
            if (!target) {
                const int id = ops->create(context, project, name, root, branch);
                if (id < 0) continue;
                for (size_t j = 0; j < project->workspaces.len; ++j) {
                    if (project->workspaces.items[j].id == id) target = &project->workspaces.items[j];
                }
            }
        }
        if (!target) continue;
        summary.any = true;
        if (restore_layouts && ops->layout(context, target->id, saved, &summary.missing_files)) {
            ++summary.restored_layouts;
        }
    }
    const StrView active = read_string(session, SV_LIT("active_workspace"), SV_LIT(""));
    for (size_t i = 0; i < project->workspaces.len; ++i) {
        if (sv_eq(str_view(&project->workspaces.items[i].name), active)) project->active_workspace = (int)i;
    }
    state->active_project_ = saved_project;
    activate_project(state, project_id);
    return summary;
}

static void mix(uint64_t *hash, uint64_t value) {
    *hash ^= value + UINT64_C(0x9e3779b97f4a7c15) + (*hash << 6) + (*hash >> 2);
}

static void hash_split(uint64_t *hash, const SplitNode *node) {
    mix(hash, (uint64_t)node->dir);
    if (node->dir == SPLIT_LEAF) {
        mix(hash, (size_t)node->pane.id);
        mix(hash, (size_t)node->pane.buffer_id * 31u);
        mix(hash, node->pane.buffer_tabs.len);
        return;
    }
    for (size_t i = 0; i < node->children.len; ++i) hash_split(hash, node->children.items[i]);
}

static uint64_t layout_fingerprint(const EditorState *state,
                                   const BufferCore *(*buffer_core)(const BufferCore *buffer)) {
    uint64_t hash = UINT64_C(1469598103934665603);
    mix(&hash, state->projects_.len);
    mix(&hash, (size_t)state->active_project_);
    for (size_t i = 0; i < state->projects_.len; ++i) {
        const Project *project = &state->projects_.items[i];
        mix(&hash, sv_hash(str_view(&project->root)));
        mix(&hash, (size_t)project->active_workspace);
        for (size_t j = 0; j < project->workspaces.len; ++j) {
            const Workspace *ws = &project->workspaces.items[j];
            mix(&hash, sv_hash(str_view(&ws->name)));
            mix(&hash, (size_t)ws->active_tab);
            mix(&hash, ws->creating);
            for (size_t k = 0; k < ws->tabs.len; ++k) {
                const Tab *tab = &ws->tabs.items[k];
                mix(&hash, (size_t)tab->active_pane_id);
                if (tab->root) hash_split(&hash, tab->root);
            }
        }
    }
    for (size_t i = 0; i < state->buffers_.len; ++i) {
        const BufferCore *buffer = buffer_core(state->buffers_.items[i]);
        mix(&hash, sv_hash(str_view(&buffer->filename)));
        mix(&hash, buffer->folds.len);
        for (size_t j = 0; j < buffer->folds.len; ++j) {
            const FoldSpan *fold = &buffer->folds.items[j];
            mix(&hash, (size_t)fold->start_row * 131u + (size_t)fold->end_row);
            mix(&hash, fold->closed);
        }
    }
    return hash;
}

bool editor_workspace_persistence_due(EditorState *state, double now,
    const BufferCore *(*buffer_core)(const BufferCore *buffer)) {
    if (!state->session_enabled_) return false;
    const uint64_t fingerprint = layout_fingerprint(state, buffer_core);
    if (!state->persistence_primed_) {
        state->persistence_primed_ = true;
        state->last_layout_fingerprint_ = fingerprint;
        return false;
    }
    if (fingerprint != state->last_layout_fingerprint_) {
        state->last_layout_fingerprint_ = fingerprint;
        state->layout_dirty_ = true;
        state->layout_dirty_since_ = now;
        return false;
    }
    if (!state->layout_dirty_ || now - state->layout_dirty_since_ < 0.5) return false;
    state->layout_dirty_ = false;
    return true;
}
