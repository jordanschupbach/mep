// Pure-C core, slice E3 of src/editor.cpp (lines 3171-5223): workspaces,
// projects, workspace-state persistence and restore, and the pane-layout
// methods that follow them (directional navigation, resizing, maximize,
// tab drag/drop between panes). A faithful translation of the C++ bodies
// (plans/PURE_C_SPRINT_PLAN.md S3, plans/pure_c_translation_brief.md); the
// C++ build keeps compiling src/editor.cpp, which stays the oracle.

#include "editor.h"
#include "editor_helpers.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/umap.h"
#include "editor_imgedit.h"
#include "editor_mepml_present.h"
#include "editor_pdf.h"
#include "editor_term.h"
#include "editor_view.h"
#include "editor_workspace.h"
#include "folds.h"
#include "git/git_job.h"
#include "job.h"
#include "json.h"
#include "persist.h"
#include "workspace_git.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__)
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#endif

// --- Local string helpers ---------------------------------------------------

// Concatenation of string views (what the C++ `a + b + c` on std::string did).
static Str e3_cat_n(const StrView *parts, size_t n) {
    Str out = STR_INIT;
    for (size_t i = 0; i < n; i++) str_append(&out, parts[i]);
    return out;
}
#define E3_CAT(...) \
    e3_cat_n((const StrView[]){__VA_ARGS__}, sizeof((const StrView[]){__VA_ARGS__}) / sizeof(StrView))
#define E3_SV(s) str_view(&(s))

// `status_message_ = msg` (msg is taken over).
static void e3_set_status(EditorState *e, Str msg) {
    str_free(&e->status_message_);
    e->status_message_ = msg;
}

static void e3_notify(EditorState *e, Str msg, EditorNotifyLevel level) {
    ed_notify(e, str_view(&msg), level);
    str_free(&msg);
}

static bool e3_is_dir(StrView path) {
    Str s = str_from(path);
    const bool r = fs_is_dir(str_cstr(&s));
    str_free(&s);
    return r;
}

static bool e3_exists(StrView path) {
    Str s = str_from(path);
    const bool r = fs_exists(str_cstr(&s));
    str_free(&s);
    return r;
}

static bool e3_all_digits(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (!isdigit((unsigned char)s.ptr[i])) return false;
    return true;
}

static int e3_atoi(StrView s) {
    Str c = str_from(s);
    const int v = atoi(str_cstr(&c));
    str_free(&c);
    return v;
}

// Spawns `argv` (git) in `cwd` (mep::git::SpawnGit); the manager takes `cb`.
static int e3_spawn_git(const StrView *argv, size_t argc, StrView cwd, const JobCallbacks *cb) {
    Str c = str_from(cwd);
    const int id = git_spawn(argv, argc, str_cstr(&c), cb);
    str_free(&c);
    return id;
}

// The project's primary checkout toplevel, else its root (the cwd every
// workspace git command runs from).
static StrView e3_git_cwd(const Project *project) {
    return project->git_toplevel.len == 0 ? str_view(&project->root) : str_view(&project->git_toplevel);
}

// A JSON null for Json::get's "missing member" result.
static const JsonValue e3_json_null;

// Json::get(key): the first member named `key`, or null.
static const JsonValue *e3_jget(const JsonValue *v, const char *key) {
    const JsonValue *m = v ? json_object_get(v, sv_from_cstr(key)) : NULL;
    return m ? m : &e3_json_null;
}
// Json::as_int(fallback)
static int e3_jint(const JsonValue *v, int fallback) {
    return v->type == JSON_NUMBER ? (int)v->number : fallback;
}
// Json::as_string(fallback) (borrowed; "" fallback only)
static StrView e3_jstr(const JsonValue *v) {
    return v->type == JSON_STRING ? str_view(&v->string) : SV_LIT("");
}

static SplitNode *e3_split_node_new(void) {
    SplitNode *node = xmalloc(sizeof *node);
    *node = (SplitNode){.dir = SPLIT_LEAF};
    editor_pane_init(&node->pane);
    return node;
}

// --- Workspaces (WORKSPACES_PLAN.md Phase 2) --------------------------------

Workspace ed_make_workspace(EditorState *e, StrView name, StrView root, StrView branch) {
    Workspace ws;
    editor_workspace_init(&ws);
    ws.id = e->next_workspace_id_++;
    str_set(&ws.name, name);
    str_set(&ws.root, root);
    str_set(&ws.branch, branch);
    int buffer_id = ed_create_empty_buffer(e);
    ed_buffer_at(e, (size_t)buffer_id)->workspace_id = ws.id;
    Tab tab;
    editor_tab_init(&tab);
    tab.root = e3_split_node_new();
    tab.root->dir = SPLIT_LEAF;
    tab.root->pane.id = e->next_pane_id_++;
    tab.root->pane.buffer_id = buffer_id;
    tab.active_pane_id = tab.root->pane.id;
    tab.id = e->next_tab_id_++;
    editor_workspace_insert_tab(&ws, ws.tabs.len, &tab);
    editor_tab_free(&tab);
    return ws;
}

const Workspace *ed_find_workspace_by_name_in(const Project *project, StrView name) {
    return editor_workspace_find_name(project, name);
}

int ed_workspace_new_in(EditorState *e, Project *project, StrView name, StrView root, StrView branch) {
    if (!workspace_valid_name(name)) {
        e3_set_status(e, E3_CAT(SV_LIT("Invalid workspace name '"), name, SV_LIT("' (use letters, digits, . _ -)")));
        return -1;
    }
    if (ed_find_workspace_by_name_in(project, name)) {
        e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), name, SV_LIT("' already exists")));
        return -1;
    }
    // Copied: `root` may view into the project, which add_workspace moves.
    Str ws_root = str_from(root.len == 0 ? str_view(&project->root) : root);
    Workspace ws = ed_make_workspace(e, name, str_view(&ws_root), branch);
    str_free(&ws_root);
    int id = ws.id;
    editor_project_add_workspace(project, &ws);
    editor_workspace_free(&ws);
    e->workspace_change_epoch_++;
    return id;
}

int ed_workspace_new(EditorState *e, StrView name, StrView root, StrView branch) {
    return ed_workspace_new_in(e, ed_mutable_active_project(e), name, root, branch);
}

Project *ed_project_of_workspace(EditorState *e, int workspace_id) {
    return (Project *)ed_project_of_workspace_2(e, workspace_id);
}

const Project *ed_project_of_workspace_2(EditorState *e, int workspace_id) {
    size_t project, workspace;
    return editor_workspace_indices(e, workspace_id, &project, &workspace) ? &e->projects_.items[project] : NULL;
}

void ed_chdir_to_active_root(EditorState *e) {
#if !defined(__EMSCRIPTEN__)
    Str root = ed_active_root(e);
#ifdef _WIN32
    // std::filesystem::current_path(p, ec): UTF-8 -> UTF-16, errors ignored.
    const int n = MultiByteToWideChar(CP_UTF8, 0, str_cstr(&root), -1, NULL, 0);
    if (n > 0) {
        wchar_t *w = xmalloc((size_t)n * sizeof *w);
        MultiByteToWideChar(CP_UTF8, 0, str_cstr(&root), -1, w, n);
        (void)_wchdir(w);
        free(w);
    }
#else
    // std::filesystem::current_path(p, ec): errors ignored.
    if (chdir(str_cstr(&root)) != 0) {
    }
#endif
    str_free(&root);
#else
    (void)e;
#endif
}

void ed_after_workspace_activated(EditorState *e) {
    ed_chdir_to_active_root(e);
    // Same "leaving a live terminal's keystroke-forwarding mode behind when
    // focus actually moves" rule as NavigatePaneDirection's own.
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
    e->workspace_change_epoch_++;
}

bool ed_workspace_switch(EditorState *e, int id) {
    Workspace *workspace = NULL;
    switch (editor_workspace_activate(e, id, &workspace)) {
        case WORKSPACE_CREATING:
            e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), E3_SV(workspace->name), SV_LIT("' is still being created")));
            return false;
        case WORKSPACE_ALREADY_ACTIVE:
            return true;
        case WORKSPACE_ACTIVATED:
            ed_after_workspace_activated(e);
            if (workspace->branch.len == 0)
                e3_set_status(e, E3_CAT(SV_LIT("workspace "), E3_SV(workspace->name)));
            else
                e3_set_status(e, E3_CAT(SV_LIT("workspace "), E3_SV(workspace->name), SV_LIT(" on branch "),
                                        E3_SV(workspace->branch)));
            return true;
        case WORKSPACE_NOT_FOUND:
            e3_set_status(e, str_from(SV_LIT("No such workspace")));
            return false;
    }
    return false;
}

void ed_workspace_next(EditorState *e) {
    const int id = editor_workspace_neighbor_id(ed_active_project(e), true);
    if (id >= 0) ed_workspace_switch(e, id);
}

void ed_workspace_previous(EditorState *e) {
    const int id = editor_workspace_neighbor_id(ed_active_project(e), false);
    if (id >= 0) ed_workspace_switch(e, id);
}

Str ed_resolve_buffer_path(EditorState *e, const BufferCore *buf, StrView path) {
    if (path.len == 0 || path_is_absolute(path)) return str_from(path);
#if defined(_WIN32)
    // A root-relative Windows path (\foo) also must not be appended to
    // the buffer directory. Drive-qualified and UNC paths are absolute.
    if (path.ptr[0] == '/' || path.ptr[0] == '\\') return str_from(path);
#endif
    // The directory this buffer's own relative names actually mean
    // (Buffer::base_dir -- the cwd it was reached from). Needed even for a
    // buffer in the *active* workspace, because a file buffer loaded from
    // a relative path never gets a workspace_id at all (FindOrCreateBuffer
    // leaves it -1), so the workspace leg below never fired for one and
    // `:w` after a workspace switch wrote to (or failed against) the newly
    // active project's root instead -- the same cwd coupling
    // Editor::OrgDocumentDir fixes on the org side.
    if (buf->base_dir.len != 0) return E3_CAT(str_view(&buf->base_dir), SV_LIT("/"), path);
    if (buf->workspace_id < 0 || buf->workspace_id == ed_active_workspace(e)->id) return str_from(path);
    const Workspace *ws = ed_find_workspace(e, buf->workspace_id);
    if (!ws || ws->root.len == 0) return str_from(path);
    return E3_CAT(str_view(&ws->root), SV_LIT("/"), path);
}

bool ed_buffer_unsavable(EditorState *e, int buffer_id) {
    // Mirrors SaveBuffer's unconditional rejects (plus terminals, which it
    // rejects via the empty-filename E32 path): the write-hook buffer and
    // every other special type (image editor, model3d, sheet, office) can
    // save, so only these three have a `modified` flag nothing can clear.
    if (ed_is_terminal_buffer(e, buffer_id)) return true;
    // A PDF pane is unsavable only while it has no unsaved markup
    // annotations; with pending highlights/notes, `:w` writes them into the
    // file's /Annots (see SaveBuffer's PDF branch), so it must NOT be
    // reported unsavable then -- otherwise :wa/:qa's own loops would skip
    // it and its `modified` flag could never clear (the E37 class -- keep
    // this skip set identical to SaveBuffer's own PDF guard).
    if (ed_is_pdf_buffer(e, buffer_id)) {
        const PdfBufferState *bs = ed_pdf_buffer_for_2(e, buffer_id);
        // PdfBufferState::HasUnsavedAnnots
        return !bs || !(bs->pending_annots.len != 0 || bs->annot_edits.len != 0 || bs->annot_deletes.len != 0);
    }
    if (ed_is_image_buffer(e, buffer_id) && !ed_get_image_editor(e, buffer_id)) return true;
    return false;
}

bool ed_workspace_has_modified_buffers(EditorState *e, int id) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *buf = ed_buffer_at_2(e, i);
        if (buf->workspace_id != id || !buf->modified || buf->deleted) continue;
        // An unclearable modified flag (an edited terminal-normal-mode
        // snapshot was the observed case) must not block workspace
        // deletion: there is no "save" the refusal could be asking for,
        // and ReleaseWorkspaceResources kills the terminal regardless.
        if (ed_buffer_unsavable(e, (int)i)) continue;
        return true;
    }
    return false;
}

Str ed_workspace_modified_buffer_names(EditorState *e, int id) {
    enum { kMaxNamed = 4 };
    Str names = STR_INIT;
    int count = 0;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *buf = ed_buffer_at_2(e, i);
        if (buf->workspace_id != id || !buf->modified || buf->deleted) continue;
        if (ed_buffer_unsavable(e, (int)i)) continue;
        count++;
        if (count > kMaxNamed) continue;
        if (names.len != 0) str_append(&names, SV_LIT(", "));
        str_append(&names, buf->filename.len == 0 ? SV_LIT("[No Name]") : str_view(&buf->filename));
    }
    if (count > kMaxNamed) str_appendf(&names, " (+%d more)", count - kMaxNamed);
    return names;
}

static bool e3_workspace_modified(const void *context, int workspace_id) {
    return ed_workspace_has_modified_buffers((EditorState *)context, workspace_id);
}

Workspace *ed_check_workspace_mutation(EditorState *e, int id, bool deleting, bool force) {
    Workspace *workspace = NULL;
    switch (editor_workspace_check_mutation(e, id, deleting, force, e3_workspace_modified, e, &workspace)) {
        case WORKSPACE_MUTATION_OK:
            return workspace;
        case WORKSPACE_MUTATION_MISSING:
            e3_set_status(e, str_from(SV_LIT("No such workspace")));
            break;
        case WORKSPACE_MUTATION_PRIMARY:
            e3_set_status(e, E3_CAT(SV_LIT("Cannot delete the primary workspace '"), E3_SV(workspace->name), SV_LIT("'")));
            break;
        case WORKSPACE_MUTATION_CREATING:
            e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), E3_SV(workspace->name), SV_LIT("' is still being created")));
            break;
        case WORKSPACE_MUTATION_MODIFIED: {
            Str names = ed_workspace_modified_buffer_names(e, id);
            e3_set_status(e, E3_CAT(SV_LIT("E37: workspace '"), E3_SV(workspace->name), SV_LIT("' has unsaved buffers: "),
                                    E3_SV(names), SV_LIT(" (add ! to override)")));
            str_free(&names);
            break;
        }
        case WORKSPACE_MUTATION_INVALID_NAME:
        case WORKSPACE_MUTATION_DUPLICATE_NAME:
            break;
    }
    return NULL;
}

bool ed_workspace_delete(EditorState *e, int id, bool force) {
    const Workspace *workspace = ed_check_workspace_mutation(e, id, true, force);
    if (!workspace) return false;
    Str name = str_from(str_view(&workspace->name));
    ed_release_workspace_resources(e, id);
    if (editor_workspace_delete_at(e, id)) ed_after_workspace_activated(e);
    e3_set_status(e, E3_CAT(SV_LIT("Deleted workspace "), E3_SV(name)));
    str_free(&name);
    return true;
}

bool ed_workspace_reset(EditorState *e, int id, bool force) {
    const Workspace *workspace = ed_check_workspace_mutation(e, id, false, force);
    if (!workspace) return false;
    ed_release_workspace_resources(e, id);
    const int buffer_id = ed_create_empty_buffer(e);
    ed_buffer_at(e, (size_t)buffer_id)->workspace_id = id;
    Tab tab;
    editor_tab_init(&tab);
    tab.root = e3_split_node_new();
    tab.root->pane.id = e->next_pane_id_++;
    tab.root->pane.buffer_id = buffer_id;
    tab.active_pane_id = tab.root->pane.id;
    tab.id = e->next_tab_id_++;
    if (editor_workspace_reset_layout(e, id, &tab)) ed_after_workspace_activated(e);
    editor_tab_free(&tab);
    // The C++ read workspace->name through the pointer taken above; looked
    // up again here (same workspace: only its tabs were replaced).
    workspace = ed_find_workspace(e, id);
    e3_set_status(e, E3_CAT(SV_LIT("Cleared workspace "), workspace ? E3_SV(workspace->name) : SV_LIT("")));
    return true;
}

void ed_release_workspace_resources(EditorState *e, int workspace_id) {
    // Kill this workspace's terminals: the PTY child would otherwise keep
    // running with no pane able to ever show it again.
    for (size_t i = 0; i < editor_term_count(e);) {
        const EditorTerminalSession *term = editor_term_at(e, i);
        const int bid = term->buffer_id;
        const bool mine = bid >= 0 && bid < (int)e->buffers_.len &&
                          ed_buffer_at(e, (size_t)bid)->workspace_id == workspace_id;
        if (!mine) {
            ++i;
            continue;
        }
#if !defined(__EMSCRIPTEN__)
        if (term->job_id > 0) job_manager_kill(term->job_id);
#endif
        editor_term_remove(e, bid);
    }
    // Soft-delete (never erase -- Buffer::deleted's own comment) so ids
    // stay stable and FindOrCreateBuffer can revive them if the workspace
    // is recreated with the same root.
    for (size_t i = 0; i < e->buffers_.len; i++) {
        BufferCore *buf = e->buffers_.items[i];
        if (buf->workspace_id == workspace_id) buf->deleted = true;
    }
    for (size_t i = 0; i < editor_imgedit_count(e);) {
        const int id = editor_imgedit_at(e, i)->buffer_id;
        if (ed_buffer_at(e, (size_t)id)->deleted) editor_imgedit_remove(e, id);
        else ++i;
    }
}

bool ed_workspace_rename(EditorState *e, int id, StrView name) {
    switch (editor_workspace_rename(e, id, name)) {
        case WORKSPACE_MUTATION_OK:
            return true;
        case WORKSPACE_MUTATION_MISSING:
            e3_set_status(e, str_from(SV_LIT("No such workspace")));
            break;
        case WORKSPACE_MUTATION_INVALID_NAME:
            e3_set_status(e, E3_CAT(SV_LIT("Invalid workspace name '"), name, SV_LIT("' (use letters, digits, . _ -)")));
            break;
        case WORKSPACE_MUTATION_DUPLICATE_NAME:
            e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), name, SV_LIT("' already exists")));
            break;
        case WORKSPACE_MUTATION_PRIMARY:
        case WORKSPACE_MUTATION_CREATING:
        case WORKSPACE_MUTATION_MODIFIED:
            break;
    }
    return false;
}

int ed_resolve_workspace_arg(EditorState *e, StrView arg) {
    if (arg.len == 0) return ed_active_workspace(e)->id;
    const Workspace *ws = ed_find_workspace_by_name(e, arg);
    if (ws) return ws->id;
    bool digits = arg.len != 0 && e3_all_digits(arg);
    if (digits) {
        int idx = e3_atoi(arg) - 1;
        if (idx >= 0 && idx < ed_workspace_count(e)) return ed_active_project(e)->workspaces.items[(size_t)idx].id;
    }
    return -1;
}

// A Lua string literal for `text` (long-bracket form, so no escaping of
// quotes/backslashes is needed; the bracket level grows past any `]=]`
// the text itself contains).
Str edh_lua_quote(StrView text) {
    Str eq = STR_INIT;
    for (;;) {
        Str close = E3_CAT(SV_LIT("]"), E3_SV(eq), SV_LIT("]"));
        const bool found = sv_find(text, str_view(&close), 0) != SV_NPOS;
        str_free(&close);
        if (!found) break;
        str_push(&eq, '=');
    }
    Str out = E3_CAT(SV_LIT("["), E3_SV(eq), SV_LIT("["), text, SV_LIT("]"), E3_SV(eq), SV_LIT("]"));
    str_free(&eq);
    return out;
}

static Str e3_trim_ws(StrView s) {
    while (s.len != 0 && isspace((unsigned char)s.ptr[s.len - 1])) s.len--;
    size_t b = 0;
    while (b < s.len && isspace((unsigned char)s.ptr[b])) b++;
    return str_from(sv_tail(s, b));
}

// --- WorkspaceCreate's git job (the C++ lambdas' captures) ---

typedef struct E3CreateJob {
    EditorState *e;
    int id;
    Str name, dir;
    Str err;  // shared std::string between on_stderr and on_exit
} E3CreateJob;

static void e3_append_line(Str *s, StrView line) {
    str_append(s, line);
    str_push(s, '\n');
}

static void e3_create_job_stderr(void *ctx, StrView line) { e3_append_line(&((E3CreateJob *)ctx)->err, line); }

static void e3_create_job_exit(void *ctx, int code) {
    E3CreateJob *job = ctx;
    EditorState *e = job->e;
    Workspace *created = ed_find_workspace_2(e, job->id);
    if (!created) return;  // pruned/closed meanwhile
    if (editor_workspace_finish_add(created, code, str_view(&job->dir), str_view(&job->name))) {
        ed_workspace_switch(e, job->id);
        e3_notify(e, E3_CAT(SV_LIT("workspace "), E3_SV(job->name), SV_LIT(" on branch "), E3_SV(job->name)),
                  EDITOR_NOTIFY_INFO);
        return;
    }
    ed_workspace_delete(e, job->id, /*force=*/true);
    Str error = editor_workspace_worktree_error(str_view(&job->err), code, str_view(&job->name), true);
    e3_notify(e, E3_CAT(SV_LIT("Workspace '"), E3_SV(job->name), SV_LIT("': "), E3_SV(error)), EDITOR_NOTIFY_ERROR);
    str_free(&error);
}

static void e3_create_job_free(void *ctx) {
    E3CreateJob *job = ctx;
    str_free(&job->name);
    str_free(&job->dir);
    str_free(&job->err);
    free(job);
}

void ed_workspace_create(EditorState *e, StrView name, bool attach_existing) {
#if !defined(__EMSCRIPTEN__)
    Project *project = ed_mutable_active_project(e);
    if (project->is_git) {
        // Decision 6: the worktree is created asynchronously and the
        // workspace only becomes real (switchable, deletable) on exit 0.
        // Until then a `creating` placeholder is drawn dimmed in the bar.
        if (!workspace_valid_name(name)) {
            e3_set_status(e, E3_CAT(SV_LIT("Invalid workspace name '"), name, SV_LIT("' (use letters, digits, . _ -)")));
            return;
        }
        if (ed_find_workspace_by_name(e, name)) {
            e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), name, SV_LIT("' already exists")));
            return;
        }
        Str dir = workspace_derive_worktree_dir(str_view(&project->root), name, str_view(&e->worktree_dir_override_));
        Workspace ws = ed_make_workspace(e, name, str_view(&dir), name);
        ws.creating = true;
        const int id = ws.id;
        editor_project_add_workspace(project, &ws);
        editor_workspace_free(&ws);
        e->workspace_change_epoch_++;

        StrList args = STRLIST_INIT;
        editor_workspace_worktree_add_args(&args, str_view(&dir), name, attach_existing);
        StrView *argv = xmalloc((args.len ? args.len : 1) * sizeof *argv);
        for (size_t i = 0; i < args.len; i++) argv[i] = str_view(&args.items[i]);
        E3CreateJob *job = xcalloc(1, sizeof *job);
        job->e = e;
        job->id = id;
        job->name = str_from(name);
        job->dir = str_from(str_view(&dir));
        JobCallbacks cb = {0};
        cb.on_stderr = e3_create_job_stderr;
        cb.on_exit = e3_create_job_exit;
        cb.ctx = job;
        cb.ctx_free = e3_create_job_free;
        // Always run from the primary checkout's toplevel, never the active
        // workspace's root, or nested worktree dirs appear ("Risks").
        int jid = e3_spawn_git(argv, args.len, e3_git_cwd(project), &cb);
        free(argv);
        strlist_free(&args);
        str_free(&dir);
        if (jid == 0) {
            Workspace *created = ed_find_workspace_2(e, id);
            if (created) created->creating = false;
            ed_workspace_delete(e, id, /*force=*/true);
            ed_notify(e, SV_LIT("Failed to run git"), EDITOR_NOTIFY_ERROR);
            return;
        }
        e3_set_status(e, E3_CAT(SV_LIT("Creating workspace "), name, SV_LIT("...")));
        return;
    }
#else
    (void)attach_existing;
#endif
    // Non-git project (decision 8): a named tab group sharing the project
    // root, created synchronously.
    int id = ed_workspace_new(e, name, SV_LIT(""), SV_LIT(""));
    if (id < 0) return;
    ed_workspace_switch(e, id);
    if (!ed_active_project(e)->is_git)
        e3_set_status(e, E3_CAT(SV_LIT("workspace "), name, SV_LIT(" (not a git repository: no worktree created)")));
}

// --- WorkspaceRemove's git job and force-confirm ---

typedef struct E3RemoveJob {
    EditorState *e;
    int id;
    Str name;
    bool force;
    Str err;
} E3RemoveJob;

typedef struct E3RemoveConfirm {
    EditorState *e;
    Str name;
} E3RemoveConfirm;

static void e3_remove_confirm_done(void *ctx, bool yes) {
    E3RemoveConfirm *c = ctx;
    if (yes) {
        ed_workspace_remove(c->e, str_view(&c->name), /*force=*/true);
    } else {
        e3_notify(c->e, E3_CAT(SV_LIT("Kept workspace '"), E3_SV(c->name), SV_LIT("'")), EDITOR_NOTIFY_INFO);
    }
}

static void e3_remove_confirm_free(void *ctx) {
    E3RemoveConfirm *c = ctx;
    str_free(&c->name);
    free(c);
}

static void e3_remove_job_stderr(void *ctx, StrView line) { e3_append_line(&((E3RemoveJob *)ctx)->err, line); }

static void e3_remove_job_exit(void *ctx, int code) {
    E3RemoveJob *job = ctx;
    EditorState *e = job->e;
    if (code == 0) {
        if (ed_workspace_delete(e, job->id, job->force))
            e3_notify(e, E3_CAT(SV_LIT("Removed workspace "), E3_SV(job->name), SV_LIT(" (branch kept)")),
                      EDITOR_NOTIFY_INFO);
        return;
    }
    Str error = editor_workspace_worktree_error(str_view(&job->err), code, str_view(&job->name), false);
    const bool needs_force = editor_workspace_worktree_needs_force(str_view(&error), job->force);
    if (needs_force) {
        str_free(&error);
        E3RemoveConfirm *c = xcalloc(1, sizeof *c);
        c->e = e;
        c->name = str_from(str_view(&job->name));
        EditorConfirmCallback done = {e3_remove_confirm_done, c, e3_remove_confirm_free};
        Str message = E3_CAT(SV_LIT("Workspace '"), E3_SV(job->name),
                             SV_LIT("' has uncommitted or untracked changes that will be "
                                    "permanently lost. Force delete it anyway?"));
        ed_begin_confirm_native_2(e, str_view(&message), /*default_yes=*/false, done, /*danger=*/true);
        str_free(&message);
        return;
    }
    e3_notify(e, E3_CAT(SV_LIT("Workspace '"), E3_SV(job->name), SV_LIT("': "), E3_SV(error)), EDITOR_NOTIFY_ERROR);
    str_free(&error);
}

static void e3_remove_job_free(void *ctx) {
    E3RemoveJob *job = ctx;
    str_free(&job->name);
    str_free(&job->err);
    free(job);
}

void ed_workspace_remove(EditorState *e, StrView arg, bool force) {
    int id = ed_resolve_workspace_arg(e, arg);
    const Workspace *ws = id >= 0 ? ed_find_workspace(e, id) : NULL;
    if (!ws) {
        e3_set_status(e, E3_CAT(SV_LIT("No such workspace: "), arg));
        return;
    }
    // The in-memory refusals (primary, creating, unsaved buffers) are
    // checked *before* touching git so a refused delete never leaves a
    // removed worktree behind.
    if (!ed_check_workspace_mutation(e, id, true, force)) return;
#if !defined(__EMSCRIPTEN__)
    const Project *project = ed_project_of_workspace_2(e, id);
    if (project && project->is_git && !sv_eq(str_view(&ws->root), str_view(&project->root))) {
        StrList args = STRLIST_INIT;
        editor_workspace_worktree_remove_args(&args, str_view(&ws->root), force);
        StrView *argv = xmalloc((args.len ? args.len : 1) * sizeof *argv);
        for (size_t i = 0; i < args.len; i++) argv[i] = str_view(&args.items[i]);
        E3RemoveJob *job = xcalloc(1, sizeof *job);
        job->e = e;
        job->id = id;
        job->name = str_from(str_view(&ws->name));
        job->force = force;
        JobCallbacks cb = {0};
        cb.on_stderr = e3_remove_job_stderr;
        cb.on_exit = e3_remove_job_exit;
        cb.ctx = job;
        cb.ctx_free = e3_remove_job_free;
        const int jid = e3_spawn_git(argv, args.len, e3_git_cwd(project), &cb);
        free(argv);
        strlist_free(&args);
        if (jid == 0) {
            ed_notify(e, SV_LIT("Failed to run git"), EDITOR_NOTIFY_ERROR);
            return;
        }
        e3_set_status(e, E3_CAT(SV_LIT("Removing worktree "), str_view(&ws->root), SV_LIT("...")));
        return;
    }
#endif
    ed_workspace_delete(e, id, force);
}

// --- ProjectDetectGit's two chained git jobs ---

typedef struct E3DetectJob {
    EditorState *e;
    int project_id;
    Str out;
} E3DetectJob;

static void e3_detect_job_free(void *ctx) {
    E3DetectJob *job = ctx;
    str_free(&job->out);
    free(job);
}

static void e3_detect_job_stdout(void *ctx, StrView line) {
    E3DetectJob *job = ctx;
    if (job->out.len == 0) {
        str_free(&job->out);
        job->out = e3_trim_ws(line);
    }
}

static void e3_worktree_list_stdout(void *ctx, StrView line) { e3_append_line(&((E3DetectJob *)ctx)->out, line); }

static void e3_worktree_list_exit(void *ctx, int code2) {
    E3DetectJob *job = ctx;
    if (code2 == 0) ed_adopt_worktrees(job->e, job->project_id, str_view(&job->out));
}

static void e3_detect_job_exit(void *ctx, int code) {
    E3DetectJob *job = ctx;
    EditorState *e = job->e;
    Project *p = ed_find_project_2(e, job->project_id);
    if (!p) return;
    if (!editor_workspace_detect_git(p, code, str_view(&job->out))) return;
    E3DetectJob *list = xcalloc(1, sizeof *list);
    list->e = e;
    list->project_id = job->project_id;
    JobCallbacks cb2 = {0};
    cb2.on_stdout = e3_worktree_list_stdout;
    cb2.on_exit = e3_worktree_list_exit;
    cb2.ctx = list;
    cb2.ctx_free = e3_detect_job_free;
    const StrView argv[] = {SV_LIT("git"), SV_LIT("worktree"), SV_LIT("list"), SV_LIT("--porcelain")};
    e3_spawn_git(argv, 4, str_view(&p->git_toplevel), &cb2);
}

void ed_project_detect_git(EditorState *e, int project_id) {
#if !defined(__EMSCRIPTEN__)
    Project *project = ed_find_project_2(e, project_id);
    if (!project) return;
    E3DetectJob *job = xcalloc(1, sizeof *job);
    job->e = e;
    job->project_id = project_id;
    JobCallbacks cb = {0};
    cb.on_stdout = e3_detect_job_stdout;
    cb.on_exit = e3_detect_job_exit;
    cb.ctx = job;
    cb.ctx_free = e3_detect_job_free;
    const StrView argv[] = {SV_LIT("git"), SV_LIT("rev-parse"), SV_LIT("--show-toplevel")};
    e3_spawn_git(argv, 3, str_view(&project->root), &cb);
#else
    (void)e;
    (void)project_id;
#endif
}

static Str e3_discovery_path(StrView value, WorkspacePathOperation operation) {
    switch (operation) {
        case WORKSPACE_PATH_CANONICAL: {
            // std::filesystem::canonical(path, ec): "" on error.
            Str in = str_from(value), out = STR_INIT;
            const bool ok = fs_realpath(str_cstr(&in), &out);
            str_free(&in);
            if (!ok) {
                str_free(&out);
                return (Str)STR_INIT;
            }
            return out;
        }
        case WORKSPACE_PATH_PARENT: {
            StrView parent, filename;
            path_split_parent(value, &parent, &filename);
            return str_from(parent);
        }
        case WORKSPACE_PATH_BASENAME: {
            StrView parent, filename;
            path_split_parent(value, &parent, &filename);
            return str_from(filename);
        }
    }
    return (Str)STR_INIT;
}

static int e3_discovery_create(void *context, Project *project, StrView name, StrView path, StrView branch) {
    return ed_workspace_new_in((EditorState *)context, project, name, path, branch);
}

WorkspaceDiscoveryOps ed_workspace_discovery_callbacks(void) {
    return (WorkspaceDiscoveryOps){e3_discovery_path, e3_discovery_create};
}

void ed_adopt_worktrees(EditorState *e, int project_id, StrView text) {
    Project *project = ed_find_project_2(e, project_id);
    if (!project) return;
    const WorkspaceDiscoveryOps ops = ed_workspace_discovery_callbacks();
    editor_workspace_discover(e, project, text, str_view(&e->worktree_dir_override_), &ops, e);
}

// --- WorkspaceAdopt's git job ---

typedef struct E3AdoptJob {
    EditorState *e;
    int project_id;
    Str path_or_branch;
    Str text;
} E3AdoptJob;

static void e3_adopt_job_stdout(void *ctx, StrView line) { e3_append_line(&((E3AdoptJob *)ctx)->text, line); }

static void e3_adopt_job_exit(void *ctx, int code) {
    E3AdoptJob *job = ctx;
    EditorState *e = job->e;
    Project *p = ed_find_project_2(e, job->project_id);
    if (!p || code != 0) {
        ed_notify(e, SV_LIT("git worktree list failed"), EDITOR_NOTIFY_ERROR);
        return;
    }
    const WorkspaceDiscoveryOps ops = ed_workspace_discovery_callbacks();
    Str path = STR_INIT, name = STR_INIT;
    int id = -1;
    const WorkspaceAdoptResult result =
        editor_workspace_adopt(p, str_view(&job->text), str_view(&job->path_or_branch), &ops, e, &path, &name, &id);
    switch (result) {
        case WORKSPACE_ADOPT_CREATED:
            ed_workspace_switch(e, id);
            e3_notify(e, E3_CAT(SV_LIT("Adopted worktree "), E3_SV(path), SV_LIT(" as workspace "), E3_SV(name)),
                      EDITOR_NOTIFY_INFO);
            break;
        case WORKSPACE_ADOPT_EXISTS:
            e3_notify(e, E3_CAT(SV_LIT("Already a workspace: "), E3_SV(name)), EDITOR_NOTIFY_INFO);
            break;
        case WORKSPACE_ADOPT_INVALID_NAME:
            e3_notify(e, E3_CAT(SV_LIT("Cannot derive a free workspace name for "), E3_SV(path)), EDITOR_NOTIFY_ERROR);
            break;
        case WORKSPACE_ADOPT_UNMATCHED:
            e3_notify(e, E3_CAT(SV_LIT("No worktree matches '"), E3_SV(job->path_or_branch), SV_LIT("'")),
                      EDITOR_NOTIFY_WARN);
            break;
        case WORKSPACE_ADOPT_CREATE_FAILED:
            break;
    }
    str_free(&path);
    str_free(&name);
}

static void e3_adopt_job_free(void *ctx) {
    E3AdoptJob *job = ctx;
    str_free(&job->path_or_branch);
    str_free(&job->text);
    free(job);
}

void ed_workspace_adopt(EditorState *e, StrView path_or_branch) {
#if !defined(__EMSCRIPTEN__)
    Project *project = ed_mutable_active_project(e);
    if (!project->is_git) {
        e3_set_status(e, str_from(SV_LIT("Not a git repository")));
        return;
    }
    if (path_or_branch.len == 0) {
        e3_set_status(e, str_from(SV_LIT("Usage: :wsadopt <path-or-branch>")));
        return;
    }
    E3AdoptJob *job = xcalloc(1, sizeof *job);
    job->e = e;
    job->project_id = project->id;
    job->path_or_branch = str_from(path_or_branch);
    JobCallbacks cb = {0};
    cb.on_stdout = e3_adopt_job_stdout;
    cb.on_exit = e3_adopt_job_exit;
    cb.ctx = job;
    cb.ctx_free = e3_adopt_job_free;
    const StrView argv[] = {SV_LIT("git"), SV_LIT("worktree"), SV_LIT("list"), SV_LIT("--porcelain")};
    e3_spawn_git(argv, 4, e3_git_cwd(project), &cb);
#else
    (void)e;
    (void)path_or_branch;
#endif
}

// --- WorkspacePrune ---

static bool e3_sv_is_directory(StrView path) { return e3_is_dir(path); }

// The C++ `drop_vanished` lambda.
static void e3_drop_vanished(EditorState *e, int project_id) {
    Project *p = ed_find_project_2(e, project_id);
    if (!p) return;
    WorkspaceIds gone = ARRAY_INIT;
    editor_workspace_collect_vanished(p, e3_sv_is_directory, &gone);
    for (size_t i = 0; i < gone.len; ++i) ed_workspace_delete(e, gone.items[i], /*force=*/true);
    if (gone.len == 0) {
        ed_notify(e, SV_LIT("No workspaces to prune"), EDITOR_NOTIFY_INFO);
    } else {
        e3_notify(e, str_printf("Pruned %zu workspace(s)", gone.len), EDITOR_NOTIFY_INFO);
    }
    array_free(&gone);
}

typedef struct E3PruneJob {
    EditorState *e;
    int project_id;
} E3PruneJob;

static void e3_prune_job_exit(void *ctx, int code) {
    (void)code;
    E3PruneJob *job = ctx;
    e3_drop_vanished(job->e, job->project_id);
}

void ed_workspace_prune(EditorState *e) {
#if !defined(__EMSCRIPTEN__)
    Project *project = ed_mutable_active_project(e);
    const int project_id = project->id;
    if (!project->is_git) {
        e3_drop_vanished(e, project_id);
        return;
    }
    E3PruneJob *job = xcalloc(1, sizeof *job);
    job->e = e;
    job->project_id = project_id;
    JobCallbacks cb = {0};
    cb.on_exit = e3_prune_job_exit;
    cb.ctx = job;
    cb.ctx_free = free;
    const StrView argv[] = {SV_LIT("git"), SV_LIT("worktree"), SV_LIT("prune")};
    e3_spawn_git(argv, 3, e3_git_cwd(project), &cb);
#else
    (void)e;
#endif
}

// --- Projects (WORKSPACES_PLAN.md Phase 9) ----------------------------------

// std::filesystem::canonical + is_directory: "" when either fails.
static Str e3_canonical_dir(StrView path) {
    Str in = str_from(path), p = STR_INIT;
    const bool ok = fs_realpath(str_cstr(&in), &p);
    str_free(&in);
    if (!ok || !fs_is_dir(str_cstr(&p))) {
        str_free(&p);
        return (Str)STR_INIT;
    }
    return p;
}

Str edh_basename_or_path(StrView root) {
    StrView parent, filename;
    path_split_parent(root, &parent, &filename);
    return str_from(filename.len == 0 ? root : filename);
}

static bool e3_project_pristine(const void *context, const Project *project) {
    return ed_project_is_pristine((EditorState *)context, project);
}
static void e3_project_switch_to(void *context, int id) { ed_project_switch((EditorState *)context, id); }
static void e3_project_make_primary(void *context, Workspace *workspace, StrView path) {
    Workspace primary = ed_make_workspace((EditorState *)context, SV_LIT("main"), path, SV_LIT(""));
    editor_workspace_move(workspace, &primary);
}
static void e3_project_activate(void *context) { ed_after_workspace_activated((EditorState *)context); }
static void e3_project_restore(void *context, int id, bool layouts) {
    ed_restore_workspace_state((EditorState *)context, id, /*keep_primary_tabs=*/false, layouts);
}
static void e3_project_detect_git(void *context, int id) { ed_project_detect_git((EditorState *)context, id); }

int ed_project_load(EditorState *e, StrView root_arg, bool *restored) {
    if (restored) *restored = false;
    Str root = e3_canonical_dir(root_arg.len == 0 ? SV_LIT(".") : root_arg);
    if (root.len == 0) {
        str_free(&root);
        e3_set_status(e, E3_CAT(SV_LIT("Not a directory: "), root_arg));
        return -1;
    }
    const WorkspaceProjectOps ops = {
        e3_project_pristine,   e3_project_switch_to, e3_project_make_primary,
        e3_project_activate,   e3_project_restore,   e3_project_detect_git,
    };
    const size_t before = e->projects_.len;
    Str name = edh_basename_or_path(str_view(&root));
    const int id = editor_workspace_load_project(e, str_view(&root), str_view(&name), restored, &ops, e);
    if (e->projects_.len != before)
        e3_set_status(e, E3_CAT(SV_LIT("project "), str_view(&ed_active_project(e)->name), SV_LIT(" ("),
                                str_view(&root), SV_LIT(")")));
    str_free(&name);
    str_free(&root);
    return id;
}

bool ed_project_switch(EditorState *e, int id) {
    Project *project = NULL;
    const WorkspaceActivation result = editor_workspace_activate_project(e, id, &project);
    if (result == WORKSPACE_ALREADY_ACTIVE) return true;
    if (result == WORKSPACE_ACTIVATED) {
        ed_after_workspace_activated(e);
        e3_set_status(e, E3_CAT(SV_LIT("project "), E3_SV(project->name), SV_LIT(" / workspace "),
                                str_view(&ed_active_workspace(e)->name)));
        return true;
    }
    e3_set_status(e, str_from(SV_LIT("No such project")));
    return false;
}

bool ed_project_close(EditorState *e, int id, bool force) {
    const Project *project = NULL;
    const Workspace *workspace = NULL;
    switch (editor_workspace_check_project_close(e, id, force, e3_workspace_modified, e, &project, &workspace)) {
        case WORKSPACE_PROJECT_CLOSE_LAST:
            e3_set_status(e, str_from(SV_LIT("Cannot close the last project")));
            return false;
        case WORKSPACE_PROJECT_CLOSE_MISSING:
            e3_set_status(e, str_from(SV_LIT("No such project")));
            return false;
        case WORKSPACE_PROJECT_CLOSE_MODIFIED: {
            Str names = ed_workspace_modified_buffer_names(e, workspace->id);
            e3_set_status(e, E3_CAT(SV_LIT("E37: project '"), E3_SV(project->name),
                                    SV_LIT("' has unsaved buffers in workspace '"), E3_SV(workspace->name),
                                    SV_LIT("': "), E3_SV(names), SV_LIT(" (add ! to override)")));
            str_free(&names);
            return false;
        }
        case WORKSPACE_PROJECT_CLOSE_CREATING:
            e3_set_status(e, E3_CAT(SV_LIT("Workspace '"), E3_SV(workspace->name), SV_LIT("' is still being created")));
            return false;
        case WORKSPACE_PROJECT_CLOSE_OK:
            break;
    }
    ed_save_workspace_state(e, id);
    for (size_t i = 0; i < project->workspaces.len; i++)
        ed_release_workspace_resources(e, project->workspaces.items[i].id);
    Str name = str_from(str_view(&project->name));
    if (editor_workspace_close_project(e, id)) ed_after_workspace_activated(e);
    e3_set_status(e, E3_CAT(SV_LIT("Closed project "), E3_SV(name)));
    str_free(&name);
    return true;
}

void ed_project_next(EditorState *e) {
    const int id = editor_workspace_neighbor_project_id(e, true);
    if (id >= 0) ed_project_switch(e, id);
}

void ed_project_previous(EditorState *e) {
    const int id = editor_workspace_neighbor_project_id(e, false);
    if (id >= 0) ed_project_switch(e, id);
}

int ed_resolve_project_arg(EditorState *e, StrView arg) {
    if (arg.len == 0) return ed_active_project(e)->id;
    for (size_t i = 0; i < e->projects_.len; i++) {
        const Project *p = &e->projects_.items[i];
        if (sv_eq(str_view(&p->name), arg) || sv_eq(str_view(&p->root), arg)) return p->id;
    }
    // std::all_of over an empty range is true, but `arg` is non-empty here.
    bool digits = e3_all_digits(arg);
    if (digits) {
        int idx = e3_atoi(arg) - 1;
        if (idx >= 0 && idx < ed_project_count(e)) return e->projects_.items[(size_t)idx].id;
    }
    Str canon = e3_canonical_dir(arg);
    if (canon.len != 0) {
        for (size_t i = 0; i < e->projects_.len; i++) {
            const Project *p = &e->projects_.items[i];
            if (sv_eq(str_view(&p->root), str_view(&canon))) {
                str_free(&canon);
                return p->id;
            }
        }
    }
    str_free(&canon);
    return -1;
}

bool ed_reroot_initial_project(EditorState *e, StrView root_arg) {
    Str root = e3_canonical_dir(root_arg);
    if (root.len == 0) {
        str_free(&root);
        e3_set_status(e, E3_CAT(SV_LIT("Not a directory: "), root_arg));
        return false;
    }
    Project *project = ed_mutable_active_project(e);
    str_set(&project->root, str_view(&root));
    Str name = edh_basename_or_path(str_view(&root));
    str_free(&project->name);
    project->name = name;
    for (size_t i = 0; i < project->workspaces.len; i++) str_set(&project->workspaces.items[i].root, str_view(&root));
    str_free(&root);
    ed_chdir_to_active_root(e);
    return true;
}

// --- Persistence (WORKSPACES_PLAN.md Phase 10) ------------------------------

enum { kWorkspaceStateVersion = 1 };

// Path of `filename` relative to `root` when it lives under it (so a moved
// repo still restores); otherwise as-is.
Str edh_relative_to_root(StrView filename, StrView root) {
    if (filename.len == 0 || filename.ptr[0] != '/') return str_from(filename);
    if (root.len != 0 && filename.len > root.len + 1 && memcmp(filename.ptr, root.ptr, root.len) == 0 &&
        filename.ptr[root.len] == '/') {
        return str_from(sv_tail(filename, root.len + 1));
    }
    return str_from(filename);
}

Str ed_workspace_state_file(EditorState *e, const Project *project) {
    (void)e;
    Str data = persist_data_dir();
    if (data.len == 0) return data;
    Str path = workspace_state_path(str_view(&data), str_view(&project->root));
    str_free(&data);
    return path;
}

static WorkspaceSessionBuffer e3_session_buffer(const void *context, const Workspace *workspace, int id) {
    EditorState *editor = (EditorState *)context;
    if (id < 0 || id >= (int)editor->buffers_.len) return (WorkspaceSessionBuffer){0};
    const BufferCore *buffer = ed_buffer_at_2(editor, (size_t)id);
    WorkspaceSessionBuffer saved = {0};
    saved.terminal = ed_get_terminal(editor, id) != NULL;
    saved.file = buffer->filename.len != 0;
    saved.omit_from_tabs = buffer->deleted || buffer->mepml_present_view;
    if (saved.file && !saved.terminal) {
        saved.path = edh_relative_to_root(str_view(&buffer->filename), str_view(&workspace->root));
    }
    return saved;
}

void ed_pane_state_json(EditorState *e, const Workspace *ws, const Pane *pane, JsonValue *out) {
    // A pane presenting a mepml deck (MepmlPresentStart) is saved as
    // its document, at the slide it shows: the view is never on disk.
    int bid = pane->buffer_id;
    CursorPos cursor = pane->cursor;
    int scroll = pane->scroll_row;
    const EditorMepmlPresent *p = editor_mepml_present(e);
    if (p->active && bid == p->view_buffer) {
        bid = p->source_buffer;
        int line = 0;
        if (p->pages.len != 0) {
            line = p->pages.items[p->page].source_line;
            if (line < 0) line = 0;
        }
        cursor = (CursorPos){line, 0};
        scroll = line;
    }
    editor_workspace_write_pane(out, ws, pane, bid, cursor, scroll, e3_session_buffer, e);
}

// Session bytes depend on this index's existing iteration order: the C++
// kept a std::unordered_map<std::string, WorkspaceFoldFile>, so this keeps
// a UMap (libstdc++'s iteration order) whose values are the bytes of an
// owned WorkspaceFoldFile pointer (UMap nodes never move, and neither do
// the heap-allocated files, so pointers handed out stay valid).
// ORDER: libstdc++ unordered_map order, reproduced by UMap.
struct WorkspaceFoldIndex {
    UMap files;
};

static WorkspaceFoldFile *e3_fold_node_file(const UMapNode *node) {
    WorkspaceFoldFile *file;
    memcpy(&file, node->value.ptr, sizeof file);
    return file;
}

static void e3_fold_node_release(UMapNode *node) {
    WorkspaceFoldFile *file = e3_fold_node_file(node);
    editor_workspace_fold_file_free(file);
    free(file);
}

void editor_workspace_fold_index_free(WorkspaceFoldIndex *index) {
    if (!index) return;
    for (UMapNode *n = umap_first(&index->files); n; n = n->next) e3_fold_node_release(n);
    umap_free(&index->files);
    free(index);
}

WorkspaceFoldFile *editor_workspace_fold_index_put(WorkspaceFoldIndex **index, StrView path) {
    if (!*index) {
        *index = xmalloc(sizeof **index);
        umap_init(&(*index)->files);
    }
    bool added = false;
    Str *value = umap_put(&(*index)->files, path, &added);
    if (added) {
        WorkspaceFoldFile *file = xcalloc(1, sizeof *file);
        str_append_n(value, (const char *)&file, sizeof file);
        return file;
    }
    WorkspaceFoldFile *file;
    memcpy(&file, value->ptr, sizeof file);
    return file;
}

const WorkspaceFoldFile *editor_workspace_fold_index_get(const WorkspaceFoldIndex *index, StrView path) {
    if (!index) return NULL;
    const UMapNode *node = umap_find(&index->files, path);
    return node ? e3_fold_node_file(node) : NULL;
}

void editor_workspace_fold_index_remove(WorkspaceFoldIndex *index, StrView path) {
    if (!index) return;
    UMapNode *node = umap_find(&index->files, path);
    if (!node) return;
    e3_fold_node_release(node);
    umap_erase_node(&index->files, node);
}

void editor_workspace_fold_index_visit(const WorkspaceFoldIndex *index, WorkspaceFoldVisit visit, void *context) {
    if (!index) return;
    for (const UMapNode *n = umap_first(&index->files); n; n = n->next)
        visit(context, str_view(&n->key), e3_fold_node_file(n));
}

void editor_workspace_fold_index_prune(WorkspaceFoldIndex *index, WorkspaceFoldPredicate keep, void *context) {
    if (!index) return;
    for (UMapNode *entry = umap_first(&index->files); entry != NULL;) {
        if (keep(context, str_view(&entry->key))) {
            entry = entry->next;
        } else {
            e3_fold_node_release(entry);
            entry = umap_erase_node(&index->files, entry);
        }
    }
}

typedef struct E3CarryOver {
    const Workspace *workspace;
    const UMap *written;  // std::unordered_set<std::string> (membership only)
    JsonValue *out;
} E3CarryOver;

static void e3_carry_over_visit(void *opaque, StrView path, const WorkspaceFoldFile *saved) {
    const E3CarryOver *carry = opaque;
    if (!sv_eq(str_view(&saved->root), str_view(&carry->workspace->root)) || saved->folds.len == 0) return;
    if (umap_has(carry->written, path)) return;
    JsonValue ranges;
    json_init(&ranges);
    editor_workspace_fold_file_write(saved, &ranges);
    if (ranges.len == 0) {
        json_free(&ranges);
        return;
    }
    Str relative = edh_relative_to_root(path, str_view(&carry->workspace->root));
    editor_workspace_append_fold_file(carry->out, str_view(&relative), &ranges);
    str_free(&relative);
    json_free(&ranges);
}

// Which folds are worth a session file. A hand-made one (provider
// "manual", from zf/zF) exists nowhere else -- lose it and it is gone. A
// provider's fold, by contrast, is rebuilt from the text itself next
// run, so the fold needs no saving; what does is the fact that the user
// *collapsed* it, which the providers' own recomputes then preserve by
// start row. So: every manual fold, and every closed one. An open
// treesitter fold in a 3000-line file is neither, and saving thousands of
// those would bloat the session file for nothing.
void ed_workspace_folds_json(EditorState *e, const Workspace *ws, JsonValue *out) {
    json_set_array(out);
    // Resolved paths this pass has already written from a live buffer --
    // the open file is the current truth, so the carry-over loop below
    // must not also emit the (older) saved entry for it.
    UMap written = UMAP_INIT;
    for (size_t bi = 0; bi < e->buffers_.len; bi++) {
        const BufferCore *buf = e->buffers_.items[bi];
        if (buf->deleted || buf->filename.len == 0) continue;
        // A file opened from the command line -- or through anything else
        // that runs before a workspace is active -- keeps workspace_id
        // -1, the same "not scoped to one workspace" marker the scratch
        // buffer carries. Those belong to the primary workspace here:
        // it's the one whose root the file was opened against, and
        // scoping them to nothing at all is what silently dropped every
        // fold in a plain `mep file.txt` session.
        if (!editor_workspace_owns_buffer(ws->id, ws->primary, buf->workspace_id)) continue;
        // Claimed before the "anything to write?" checks below, not
        // after: a file opened this session speaks for itself either way,
        // and if the answer is "nothing", that is a zE or a zd the
        // carry-over loop must respect rather than undo.
        Str absolute = ed_buffer_absolute_path(e, buf);
        umap_insert(&written, str_view(&absolute), SV_LIT(""));
        if (buf->folds.len == 0) {
            str_free(&absolute);
            continue;
        }
        JsonValue ranges;
        json_init(&ranges);
        StrView *views = xmalloc((buf->lines.len ? buf->lines.len : 1) * sizeof *views);
        for (size_t i = 0; i < buf->lines.len; i++) views[i] = str_view(&buf->lines.items[i]);
        for (size_t fi = 0; fi < buf->folds.len; fi++) {
            const FoldSpan *f = &buf->folds.items[fi];
            if (!editor_workspace_persist_fold(f)) continue;
            FoldAnchorC anchor = fold_anchor_for(views, buf->lines.len, f->start_row, f->end_row);
            editor_workspace_append_fold(&ranges, f, str_view(&anchor.head), str_view(&anchor.tail),
                                         str_view(&anchor.before), str_view(&anchor.after));
            fold_anchor_free(&anchor);
        }
        free(views);
        if (ranges.len == 0) {
            json_free(&ranges);
            str_free(&absolute);
            continue;
        }
        // The *resolved* path made relative, not Buffer::filename as it
        // stands: a file opened from the command line keeps the relative
        // name it was typed with ("main.py"), which RelativeToRoot passes
        // through untouched and the restore then resolves against the
        // workspace root -- a different directory entirely from the one
        // it was opened in. That asymmetry wrote `mep main.py`'s folds
        // under a path that does not exist, where nothing could ever read
        // them back and the carry-over below kept rewriting them, so the
        // file ended up with two "main.py" entries whose ranges had
        // drifted apart.
        Str relative = edh_relative_to_root(str_view(&absolute), str_view(&ws->root));
        editor_workspace_append_fold_file(out, str_view(&relative), &ranges);
        json_free(&ranges);
        str_free(&relative);
        str_free(&absolute);
    }
    // Carried over from the session file this run read: a file whose
    // folds were saved last time but that nobody opened this time has no
    // buffer to walk, and writing only the walked ones would quietly
    // throw its folds away on the next quit. Only the entries that came
    // in under *this* workspace, so a path saved under two of them stays
    // where it was rather than being duplicated into both.
    E3CarryOver context = {ws, &written, out};
    editor_workspace_fold_index_visit(e->saved_folds_, e3_carry_over_visit, &context);
    umap_free(&written);
}

static void e3_session_pane(const void *context, const Workspace *workspace, const Pane *pane, JsonValue *out) {
    ed_pane_state_json((EditorState *)context, workspace, pane, out);
}

static void e3_session_folds(const void *context, const Workspace *workspace, JsonValue *out) {
    ed_workspace_folds_json((EditorState *)context, workspace, out);
}

JsonValue ed_workspace_state_json(EditorState *e, const Project *project) {
    // The C++ built this C value, then round-tripped it through Json
    // (FromC/ToC keep member order and duplicates), so it is returned as is.
    JsonValue session;
    json_init(&session);
    const WorkspaceSessionOps ops = {e3_session_pane, e3_session_folds};
    editor_workspace_session(&session, kWorkspaceStateVersion, project, &ops, e);
    return session;
}

bool ed_save_workspace_state(EditorState *e, int project_id) {
#if defined(__EMSCRIPTEN__)
    (void)e;
    (void)project_id;
    return false;
#else
    if (!e->session_enabled_) return false;
    const Project *project = ed_find_project(e, project_id);
    if (!project) return false;
    // A pristine project (the cwd bootstrap sitting on the dashboard) has
    // nothing to save, and writing its empty state would overwrite the
    // real session that opening it from Projects is about to restore.
    if (ed_project_is_pristine(e, project)) return false;
    Str path = ed_workspace_state_file(e, project);
    if (path.len == 0) {
        str_free(&path);
        return false;
    }
    ed_refresh_saved_folds_from_buffers(e, project);
    {
        // mkdir(parent_path(path), 0755): one level, errors ignored.
        StrView parent, filename;
        path_split_parent(str_view(&path), &parent, &filename);
        Str dir = str_from(parent);
#ifdef _WIN32
        (void)fs_mkdir(str_cstr(&dir));
#else
        (void)mkdir(str_cstr(&dir), 0755);
#endif
        str_free(&dir);
    }
    JsonValue state = ed_workspace_state_json(e, project);
    const bool ok = persist_write_json_file(str_cstr(&path), &state);
    json_free(&state);
    str_free(&path);
    return ok;
#endif
}

void ed_save_all_workspace_state(EditorState *e) {
    for (size_t i = 0; i < e->projects_.len; i++) ed_save_workspace_state(e, e->projects_.items[i].id);
}

// --- Restore (the inverse of WorkspaceStateJson above) -------

// Undoes RelativeToRoot: a saved `buffer` entry is relative to the
// workspace root unless it lived outside it, in which case it was written
// absolute and is used as-is.
static Str e3_absolute_from_root(StrView saved, StrView root) {
    if (saved.len == 0 || saved.ptr[0] == '/' || root.len == 0) return str_from(saved);
    return E3_CAT(root, SV_LIT("/"), saved);
}

typedef struct E3RestoreContext {
    EditorState *editor;
    int workspace_id;
    StrView root;
    const StrMap *tree_buffers;  // path -> int
    PendingPaneRestoreList *pending;
} E3RestoreContext;

static SplitNode *e3_restore_new_split(void *context) {
    (void)context;
    return e3_split_node_new();
}

static void e3_restore_pane(void *opaque, Pane *pane, const WorkspaceSavedPane *saved) {
    E3RestoreContext *restore = opaque;
    EditorState *editor = restore->editor;
    // Install a valid placeholder before any pane can be focused and
    // loaded. Relative writes use the restored workspace's directory.
    const int placeholder = ed_create_empty_buffer(editor);
    BufferCore *buffer = ed_buffer_at(editor, (size_t)placeholder);
    buffer->workspace_id = restore->workspace_id;
    if (restore->root.len != 0) str_set(&buffer->base_dir, restore->root);
    pane->id = editor->next_pane_id_++;
    editor_pane_replace_buffer(pane, placeholder);

    PendingPaneRestore p;
    pending_pane_restore_init(&p);
    p.pane_id = pane->id;
    p.saved_pane_id = saved->id;
    p.placeholder_buffer = placeholder;
    p.kind = str_from(saved->kind);
    p.file = str_from(saved->file);
    if (sv_eq(str_view(&p.kind), SV_LIT("file"))) {
        Str abs = e3_absolute_from_root(str_view(&p.file), restore->root);
        if (strmap_has(restore->tree_buffers, str_view(&abs))) str_set(&p.kind, SV_LIT("directory"));
        str_free(&abs);
    }
    for (size_t i = 0; i < saved->tab_count; ++i) strlist_push(&p.buffer_tabs, saved->tabs[i]);
    p.cursor_row = saved->cursor.row;
    p.cursor_col = saved->cursor.col;
    p.scroll_row = saved->scroll;
    array_push(restore->pending, p);
}

SplitNode *ed_build_split_from_state(EditorState *e, const JsonValue *node, int workspace_id, StrView root,
                                     const StrMap *tree_buffers, PendingPaneRestoreList *pending) {
    E3RestoreContext context = {e, workspace_id, root, tree_buffers, pending};
    const WorkspaceRestoreOps ops = {e3_restore_new_split, e3_restore_pane};
    return editor_workspace_read_split(node, &ops, &context);
}

// DirectoryPaneBuffer's `find` lambda.
static int e3_find_directory_buffer(EditorState *e, StrView dir, int ws) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        const BufferCore *b = ed_buffer_at_2(e, i);
        if (b->deleted || !sv_eq(str_view(&b->filename), dir)) continue;
        if (b->workspace_id != ws && b->workspace_id != -1) continue;
        return (int)i;
    }
    return -1;
}

int ed_directory_pane_buffer(EditorState *e, StrView dir) {
    // A file-tree/navigator pane is saved as a "file" pane whose path is the
    // directory it is rooted at, and LoadFile hands a directory to the
    // on_directory_open hook (kBuiltinFileTree's mep.tree_open) rather than
    // opening it in the current pane -- the hook picks its own pane, doing a
    // split-left whenever nothing already shows the tree buffer. Running
    // that in the middle of rebuilding a saved layout would add a *second*
    // tree pane beside the restored one, so the hook is run once here purely
    // to materialize the buffer, and RestoreWorkspaceLayout then places that
    // buffer in the pane the session file actually put it in.
    // Each workspace has a tree of its own (kBuiltinFileTree keeps one per
    // workspace), so only this workspace's counts: another workspace on the
    // same root (a non-git `:wsnew`) must not lend it its tree.
    const int ws = ed_active_workspace(e)->id;
    const int existing = e3_find_directory_buffer(e, dir, ws);
    if (existing >= 0) return existing;
    ed_load_file(e, dir, false);
    return e3_find_directory_buffer(e, dir, ws);
}

static bool e3_int_list_contains(const EdIntList *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

// std::remove + erase of every `v` in a pane's buffer_tabs.
static void e3_buffer_tabs_remove_all(PaneBufferTabs *l, int v) {
    size_t w = 0;
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] != v) l->items[w++] = l->items[i];
    l->len = w;
}

// ApplyPaneRestore's `load` lambda.
static bool e3_restore_load(EditorState *e, StrView relative, StrView root, EdIntList *tabs, int *missing_files) {
    Str path = e3_absolute_from_root(relative, root);
    if (path.len == 0 || !fs_exists(str_cstr(&path))) {
        str_free(&path);
        (*missing_files)++;
        return false;
    }
    ed_load_file(e, str_view(&path), false);
    str_free(&path);
    const int bid = ed_cur_pane(e)->buffer_id;
    if (bid >= 0 && bid < (int)e->buffers_.len && !e3_int_list_contains(tabs, bid)) {
        array_push(tabs, bid);
    }
    return true;
}

void ed_apply_pane_restore(EditorState *e, const PendingPaneRestore *pending, StrView root, const StrMap *tree_buffers,
                           int *missing_files) {
    ed_focus_pane_by_id(e, pending->pane_id);
    if (ed_active_tab(e)->active_pane_id != pending->pane_id) return;
    if (sv_eq(str_view(&pending->kind), SV_LIT("directory"))) {
        // Already materialized by RestoreWorkspaceLayout's first pass; all
        // that is left is to show it here instead of letting the hook decide
        // where it goes. Each workspace has one tree buffer (kBuiltinFileTree),
        // so two saved tree panes in one workspace restore to the same
        // buffer -- which is what opening the tree twice does in a running
        // mep anyway.
        Str abs = e3_absolute_from_root(str_view(&pending->file), root);
        const int *it = strmap_get(tree_buffers, str_view(&abs));
        str_free(&abs);
        if (it && *it >= 0) {
            Pane *tree_pane = ed_cur_pane(e);
            tree_pane->buffer_id = *it;
            array_clear(&tree_pane->buffer_tabs);
            array_push(&tree_pane->buffer_tabs, *it);
            tree_pane->buffer_tab_index = 0;
        }
    } else if (sv_eq(str_view(&pending->kind), SV_LIT("terminal"))) {
        // A saved terminal restores as a fresh interactive shell in the
        // same pane: neither the scrollback nor the process it was running
        // is (or could be) persisted, so the pane comes back as a shell at
        // the workspace root, which is where it started life anyway.
        ed_open_terminal_in_place(e, SV_LIT(""));
    } else if (sv_eq(str_view(&pending->kind), SV_LIT("file"))) {
        // Background tabs first and the visible file last, so the pane
        // lands on the buffer it was showing. Pane::buffer_tab_index isn't
        // saved, so the restored tab order is the saved order with the
        // visible file appended rather than exactly where it sat.
        EdIntList tabs = ARRAY_INIT;
        for (size_t i = 0; i < pending->buffer_tabs.len; i++)
            e3_restore_load(e, str_view(&pending->buffer_tabs.items[i]), root, &tabs, missing_files);
        e3_restore_load(e, str_view(&pending->file), root, &tabs, missing_files);
        if (tabs.len != 0) {
            // `load` appends in call order, so the last entry is the file
            // that was visible -- or, when that one alone has vanished, the
            // last background tab that did load, which leaves the pane on
            // something rather than on a blank.
            Pane *pane = ed_cur_pane(e);
            array_clear(&pane->buffer_tabs);
            for (size_t i = 0; i < tabs.len; i++) array_push(&pane->buffer_tabs, tabs.items[i]);
            pane->buffer_tab_index = (int)tabs.len - 1;
            pane->buffer_id = tabs.items[tabs.len - 1];
        }
        array_free(&tabs);
    }
    // "empty": the placeholder buffer *is* the restored pane, so there is
    // nothing to load and nothing to retire.
    Pane *pane = ed_cur_pane(e);
    if (pane->buffer_id != pending->placeholder_buffer && pending->placeholder_buffer >= 0 &&
        pending->placeholder_buffer < (int)e->buffers_.len) {
        // Same retire-the-throwaway step as OpenFileInPane's, so a restore
        // doesn't leave one stray [No Name] per pane behind in `:ls`.
        ed_buffer_at(e, (size_t)pending->placeholder_buffer)->deleted = true;
        e3_buffer_tabs_remove_all(&pane->buffer_tabs, pending->placeholder_buffer);
        if (pane->buffer_tab_index >= (int)pane->buffer_tabs.len) {
            pane->buffer_tab_index = (int)pane->buffer_tabs.len - 1;
        }
        if (pane->buffer_tab_index < 0) pane->buffer_tab_index = 0;
    }
    ed_ensure_buffer_tab_seeded(e, pane);
    // Cursor and scroll last: LoadFile resets both to the top of whatever
    // it opened. ClampCursor because the file may have been edited by
    // something else between the save and now (or shrunk on disk), and a
    // saved row past its new end would otherwise be out of range.
    pane->cursor = (CursorPos){pending->cursor_row, pending->cursor_col};
    pane->scroll_row = pending->scroll_row;
    ed_clamp_cursor(e);
}

// ReleaseDiscardedPaneResources' `walk` lambda.
static void e3_release_discarded_walk(EditorState *e, const SplitNode *node) {
    if (node->dir != SPLIT_LEAF) {
        for (size_t i = 0; i < node->children.len; i++) e3_release_discarded_walk(e, node->children.items[i]);
        return;
    }
    const int bid = node->pane.buffer_id;
    if (bid < 0 || bid >= (int)e->buffers_.len) return;
    const EditorTerminalSession *term = ed_get_terminal(e, bid);
    if (term) {
        // Same argument ReleaseWorkspaceResources makes: the pane this
        // terminal lived in is about to stop existing, and the PTY
        // child would otherwise keep running with nothing able to ever
        // show it again.
#if !defined(__EMSCRIPTEN__)
        if (term->job_id > 0) job_manager_kill(term->job_id);
#endif
        editor_term_remove(e, bid);
        ed_buffer_at(e, (size_t)bid)->deleted = true;
        return;
    }
    // Otherwise only the untouched placeholder a fresh workspace comes
    // with (MakeWorkspace/WorkspaceReset) is retired -- the same "empty,
    // unnamed, unmodified" test DropUnusedInitialBuffer uses. A real
    // buffer stays in the list even though no pane shows it any more,
    // so `:wsrestore` can never be a way to lose work.
    BufferCore *buf = ed_buffer_at(e, (size_t)bid);
    if (!buf->deleted && buf->filename.len == 0 && !buf->modified && buf->lines.len == 1 &&
        buf->lines.items[0].len == 0) {
        buf->deleted = true;
    }
}

void ed_release_discarded_pane_resources(EditorState *e, int workspace_id) {
    Workspace *ws = ed_find_workspace_2(e, workspace_id);
    if (!ws) return;
    for (size_t t = 0; t < ws->tabs.len; t++) {
        if (ws->tabs.items[t].root) e3_release_discarded_walk(e, ws->tabs.items[t].root);
    }
}

typedef struct E3DirectoryScan {
    EditorState *editor;
    StrView root;
    StrMap *buffers;  // path -> int
} E3DirectoryScan;

static void e3_visit_directory(void *opaque, StrView relative) {
    E3DirectoryScan *state = opaque;
    Str path = e3_absolute_from_root(relative, state->root);
    if (path.len == 0 || !fs_is_dir(str_cstr(&path)) || strmap_has(state->buffers, str_view(&path))) {
        str_free(&path);
        return;
    }
    // `state.buffers[path] = DirectoryPaneBuffer(path)`: the C++ evaluated
    // the right-hand side first under C++17's assignment sequencing.
    const int bid = ed_directory_pane_buffer(state->editor, str_view(&path));
    *(int *)strmap_put(state->buffers, str_view(&path), NULL) = bid;
    str_free(&path);
}

bool ed_restore_workspace_layout(EditorState *e, int workspace_id, const JsonValue *wj, int *missing_files) {
    // Validated as a whole before any of it is rebuilt, so a truncated or
    // hand-edited session file leaves the workspace untouched for the
    // caller to lay out by default, never half-restored on screen.
    if (!workspace_valid_state_tabs(e3_jget(wj, "tabs"))) return false;
    int pi = -1, wi = -1;
    for (size_t p = 0; p < e->projects_.len; p++) {
        for (size_t w = 0; w < e->projects_.items[p].workspaces.len; w++) {
            if (e->projects_.items[p].workspaces.items[w].id != workspace_id) continue;
            pi = (int)p;
            wi = (int)w;
        }
    }
    if (pi < 0) return false;
    // The target workspace has to *be* the active one for the rest of this:
    // CreateEmptyBuffer scopes new buffers to the active workspace, and
    // LoadFile/OpenTerminalInPlace fill the active pane of its active tab.
    // The caller puts the intended active project/workspace back afterwards.
    e->active_project_ = pi;
    e->projects_.items[(size_t)pi].active_workspace = wi;
    ed_chdir_to_active_root(e);
    Str root_owned = str_from(str_view(&e->projects_.items[(size_t)pi].workspaces.items[(size_t)wi].root));
    const StrView root = str_view(&root_owned);

    // First pass, before a single pane is rebuilt: materialize the buffer
    // behind every file-tree pane in the saved layout (see
    // DirectoryPaneBuffer for why it cannot happen inline with the rest).
    // The panes its hook splits off in the process belong to the tab this
    // restore is about to replace, so they go away with it.
    StrMap tree_buffers;  // std::map<std::string, int>: lookups only
    strmap_init(&tree_buffers, sizeof(int));
    E3DirectoryScan scan = {e, root, &tree_buffers};
    const JsonValue *saved_tabs = e3_jget(wj, "tabs");
    for (size_t i = 0; i < saved_tabs->len; ++i) {
        editor_workspace_scan_files(json_object_get(&saved_tabs->items[i], SV_LIT("root")), e3_visit_directory, &scan);
    }

    // Build every tab before installing any of them.
    LayoutTabs built = ARRAY_INIT;
    ARRAY(PendingPaneRestoreList) pending = ARRAY_INIT;
    EdIntList active_panes = ARRAY_INIT;
    for (size_t i = 0; i < saved_tabs->len; ++i) {
        const JsonValue *tj = &saved_tabs->items[i];
        Tab tab;
        editor_tab_init(&tab);
        tab.id = e->next_tab_id_++;
        PendingPaneRestoreList leaves = ARRAY_INIT;
        const JsonValue *layout = json_object_get(&saved_tabs->items[i], SV_LIT("root"));
        tab.root = ed_build_split_from_state(e, layout, workspace_id, root, &tree_buffers, &leaves);
        // Saved pane ids are last run's (Tab::id's own comment): the
        // rebuilt tree has fresh ones, so the saved `active_pane` is
        // matched through what the build just recorded, falling back to the
        // first pane when it names one that no longer appears.
        const int saved_active = e3_jint(e3_jget(tj, "active_pane"), -1);
        int active = leaves.len == 0 ? 0 : leaves.items[0].pane_id;
        for (size_t l = 0; l < leaves.len; l++) {
            if (leaves.items[l].saved_pane_id == saved_active) active = leaves.items[l].pane_id;
        }
        tab.active_pane_id = active;
        array_push(&built, tab);
        array_push(&pending, leaves);
        array_push(&active_panes, active);
    }

    ed_release_discarded_pane_resources(e, workspace_id);
    {
        Workspace *ws = &e->projects_.items[(size_t)pi].workspaces.items[(size_t)wi];
        for (size_t t = 0; t < ws->tabs.len; t++) editor_tab_free(&ws->tabs.items[t]);
        array_clear(&ws->tabs);
        for (size_t t = 0; t < built.len; t++) editor_workspace_insert_tab(ws, ws->tabs.len, &built.items[t]);
        ws->active_tab = 0;
        ws->layout_restored = true;
    }
    for (size_t t = 0; t < built.len; t++) editor_tab_free(&built.items[t]);
    array_free(&built);

    // Content second, one tab at a time -- ActiveTab() is what LoadFile and
    // OpenTerminalInPlace reach for, so each tab takes its turn as the
    // active one.
    for (size_t t = 0; t < pending.len; t++) {
        e->projects_.items[(size_t)pi].workspaces.items[(size_t)wi].active_tab = (int)t;
        for (size_t l = 0; l < pending.items[t].len; l++)
            ed_apply_pane_restore(e, &pending.items[t].items[l], root, &tree_buffers, missing_files);
    }

    // Focus last: filling panes moved it around (every ApplyPaneRestore
    // focuses the pane it loads into), so the saved active tab and pane are
    // reapplied on top rather than being what survived the loop.
    Workspace *ws = &e->projects_.items[(size_t)pi].workspaces.items[(size_t)wi];
    for (size_t t = 0; t < ws->tabs.len && t < active_panes.len; t++) {
        ws->tabs.items[t].active_pane_id = active_panes.items[t];
    }
    const int saved_tab = e3_jint(e3_jget(wj, "active_tab"), 0);
    ws->active_tab = (saved_tab >= 0 && saved_tab < (int)ws->tabs.len) ? saved_tab : 0;
    // Folds after the files are open (nothing to fold before that) and
    // after the focus fixup, since this touches buffers rather than panes
    // and must not move the cursor.
    ed_restore_workspace_folds(e, wj, root);

    // A restored terminal pane left Mode::Terminal behind (see
    // OpenTerminalInPlaceArgv's tail) even when the pane that ends up
    // focused isn't one; AfterWorkspaceActivated's own guard, applied here
    // because the caller may activate a different workspace entirely.
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);

    for (size_t t = 0; t < pending.len; t++) pending_pane_restore_list_free(&pending.items[t]);
    array_free(&pending);
    array_free(&active_panes);
    strmap_free(&tree_buffers);
    str_free(&root_owned);
    return true;
}

void ed_restore_workspace_folds(EditorState *e, const JsonValue *wj, StrView root) {
    const JsonValue *folds = e3_jget(wj, "folds");
    if (folds->type != JSON_ARRAY) return;  // Json::items() of a non-array is empty
    for (size_t k = 0; k < folds->len; k++) {
        const JsonValue *entry = &folds->items[k];
        if (entry->type != JSON_OBJECT) continue;
        const StrView saved = e3_jstr(e3_jget(entry, "buffer"));
        Str path = e3_absolute_from_root(saved, root);
        if (path.len == 0) {
            str_free(&path);
            continue;
        }
        // Remembered whether or not the file is open right now: it may be
        // opened later in this session (the tree, :e, a second pane), and
        // even if it never is, the next save has to write these folds back
        // out instead of dropping the file from the session file for not
        // having been looked at. See Editor::saved_folds_.
        const JsonValue *ranges = e3_jget(entry, "ranges");
        editor_workspace_fold_file_read(editor_workspace_fold_index_put(&e->saved_folds_, str_view(&path)), root, ranges);
        // By index, since the fixup below takes a buffer id.
        for (size_t bi = 0; bi < e->buffers_.len; bi++) {
            BufferCore *candidate = ed_buffer_at(e, bi);
            if (candidate->deleted || candidate->filename.len == 0) continue;
            // Buffer::filename is absolute when the file was opened
            // through a restore and relative when it came off the command
            // line, so compare resolved paths: matching the relative name
            // directly would let one workspace's saved "notes.txt" land on
            // another workspace's open notes.txt.
            Str abs = ed_buffer_absolute_path(e, candidate);
            const bool same = sv_eq(str_view(&abs), str_view(&path));
            str_free(&abs);
            if (!same) continue;
            ed_apply_saved_folds(e, candidate);
            // The panes' saved cursors were put back before this ran (the
            // restore applies folds last, so it can't move them), and a
            // cursor inside a fold that is now closed would be drawn a
            // line off its own text.
            ed_snap_pane_cursors_out_of_closed_folds(e, (int)bi);
        }
        str_free(&path);
    }
}

void ed_apply_saved_folds(EditorState *e, BufferCore *buf) {
    if (!e->saved_folds_ || buf->filename.len == 0) return;
    Str path = ed_buffer_absolute_path(e, buf);
    const WorkspaceFoldFile *saved = editor_workspace_fold_index_get(e->saved_folds_, str_view(&path));
    str_free(&path);
    if (!saved) return;
    const int dropped = editor_workspace_fold_file_apply(saved, &buf->folds, &buf->lines);
    ed_normalize_folds(buf);
    if (dropped > 0) {
        Str msg = str_printf("%d%s dropped: the lines they covered are no longer in this file", dropped,
                             dropped == 1 ? " saved fold was" : " saved folds were");
        ed_set_status_message(e, str_view(&msg));
        str_free(&msg);
    }
}

static bool e3_fold_path_exists(void *context, StrView path) {
    (void)context;
    return e3_exists(path);
}

void ed_refresh_saved_folds_from_buffers(EditorState *e, const Project *project) {
    // Entries for files that are no longer there. Without this the
    // carry-over writes a vanished path back into the session file on
    // every save, forever -- and a ghost like that is how a file ends up
    // with two entries under one name (see WorkspaceFoldsJson's own note
    // on the relative-filename asymmetry that created them), whose two
    // sets of ranges then both land on whatever buffer does resolve to
    // that path.
    editor_workspace_fold_index_prune(e->saved_folds_, e3_fold_path_exists, NULL);
    for (size_t bi = 0; bi < e->buffers_.len; bi++) {
        const BufferCore *buf = e->buffers_.items[bi];
        if (buf->deleted || buf->filename.len == 0) continue;
        // The same scoping WorkspaceFoldsJson applies: an exact workspace
        // match, else the primary workspace for a buffer that was opened
        // before any workspace was active (workspace_id -1).
        const Workspace *ws = NULL;
        for (size_t w = 0; w < project->workspaces.len; w++) {
            if (project->workspaces.items[w].id == buf->workspace_id) ws = &project->workspaces.items[w];
        }
        if (ws == NULL && buf->workspace_id < 0) {
            for (size_t w = 0; w < project->workspaces.len; w++) {
                if (project->workspaces.items[w].primary) ws = &project->workspaces.items[w];
            }
        }
        if (ws == NULL) continue;
        Str path = ed_buffer_absolute_path(e, buf);
        if (path.len == 0) {
            str_free(&path);
            continue;
        }
        // No folds left means exactly that -- a zE or a zd, which the
        // carry-over must not quietly undo the next time this file is
        // opened.
        if (buf->folds.len == 0) {
            editor_workspace_fold_index_remove(e->saved_folds_, str_view(&path));
            str_free(&path);
            continue;
        }
        WorkspaceFoldFile *saved = editor_workspace_fold_index_put(&e->saved_folds_, str_view(&path));
        editor_workspace_fold_file_capture(saved, str_view(&ws->root), buf->folds.items, buf->folds.len, &buf->lines);
        str_free(&path);
    }
}

// Reads `path` as a JSON document (ReadJsonFile); false (and *doc left
// null) when unreadable or malformed.
static bool e3_read_json_file(StrView path, JsonValue *doc) {
    Str p = str_from(path);
    const bool ok = persist_read_json_file(str_cstr(&p), doc);
    str_free(&p);
    return ok;
}

bool ed_restore_folds_only(EditorState *e, int project_id) {
#if defined(__EMSCRIPTEN__)
    (void)e;
    (void)project_id;
    return false;
#else
    if (!e->session_enabled_) return false;
    const Project *project = ed_find_project(e, project_id);
    if (!project) return false;
    Str path = ed_workspace_state_file(e, project);
    if (path.len == 0 || !fs_exists(str_cstr(&path))) {
        str_free(&path);
        return false;
    }
    JsonValue doc;
    json_init(&doc);
    // Silent about a malformed or future-versioned file, unlike
    // RestoreWorkspaceState's own warnings: this runs on a startup that
    // asked for nothing to be restored, so a session file it cannot read
    // costs the user nothing and is not worth a notification.
    const bool ok = e3_read_json_file(str_view(&path), &doc);
    str_free(&path);
    if (!ok || doc.type != JSON_OBJECT || e3_jget(&doc, "workspaces")->type != JSON_ARRAY ||
        e3_jint(e3_jget(&doc, "version"), 0) != kWorkspaceStateVersion) {
        json_free(&doc);
        return false;
    }
    // Every saved workspace, not just the primary one: the file that was
    // opened may well live in a worktree, and RestoreWorkspaceFolds keys
    // off resolved paths, so a workspace whose files aren't open simply
    // contributes nothing.
    const JsonValue *workspaces = e3_jget(&doc, "workspaces");
    for (size_t i = 0; i < workspaces->len; i++) {
        const JsonValue *wj = &workspaces->items[i];
        if (wj->type != JSON_OBJECT) continue;
        ed_restore_workspace_folds(e, wj, e3_jstr(e3_jget(wj, "root")));
    }
    json_free(&doc);
    return true;
#endif
}

static void e3_project_restore_folds(void *context, const JsonValue *workspace, StrView root) {
    // Copied: `root` may view into the session tree, which is not modified
    // here, but RestoreWorkspaceFolds took a std::string copy.
    Str r = str_from(root);
    ed_restore_workspace_folds((EditorState *)context, workspace, str_view(&r));
    str_free(&r);
}
static bool e3_project_restore_is_directory(void *context, StrView root) {
    (void)context;
    return e3_is_dir(root);
}
static int e3_project_restore_create(void *context, Project *target, StrView name, StrView root, StrView branch) {
    return ed_workspace_new_in((EditorState *)context, target, name, root, branch);
}
static bool e3_project_restore_layout(void *context, int workspace, const JsonValue *saved, int *missing) {
    return ed_restore_workspace_layout((EditorState *)context, workspace, saved, missing);
}

bool ed_restore_workspace_state(EditorState *e, int project_id, bool keep_primary_tabs, bool restore_layouts) {
#if defined(__EMSCRIPTEN__)
    (void)e;
    (void)project_id;
    (void)keep_primary_tabs;
    (void)restore_layouts;
    return false;
#else
    Project *project = ed_find_project_2(e, project_id);
    if (!project) return false;
    Str path = ed_workspace_state_file(e, project);
    if (path.len == 0 || !fs_exists(str_cstr(&path))) {
        str_free(&path);
        return false;
    }
    JsonValue doc;
    json_init(&doc);
    if (!e3_read_json_file(str_view(&path), &doc) || doc.type != JSON_OBJECT ||
        e3_jget(&doc, "workspaces")->type != JSON_ARRAY) {
        e3_notify(e, E3_CAT(SV_LIT("Ignoring malformed workspace session file "), E3_SV(path)), EDITOR_NOTIFY_WARN);
        json_free(&doc);
        str_free(&path);
        return false;
    }
    if (e3_jint(e3_jget(&doc, "version"), 0) != kWorkspaceStateVersion) {
        ed_notify(e, SV_LIT("Ignoring workspace session file with unknown version"), EDITOR_NOTIFY_WARN);
        json_free(&doc);
        str_free(&path);
        return false;
    }
    const WorkspaceProjectRestoreOps ops = {
        e3_project_restore_folds,
        e3_project_restore_is_directory,
        e3_project_restore_create,
        e3_project_restore_layout,
    };
    const WorkspaceRestoreSummary summary =
        editor_workspace_restore_project(e, project, &doc, keep_primary_tabs, restore_layouts, &ops, e);
    json_free(&doc);
    ed_after_workspace_activated(e);
    if (summary.pruned > 0)
        e3_notify(e, str_printf("Restored workspaces: %d workspace(s) pruned (worktree gone)", summary.pruned),
                  EDITOR_NOTIFY_WARN);
    // One line per restore, not one per skipped file: a project that has
    // moved on since the last session (a branch switched, a scratch file
    // deleted) can easily have several, and each pane that lost its file is
    // visibly empty anyway.
    if (summary.missing_files > 0) {
        e3_notify(e, str_printf("Restored layout: skipped %d file(s) that no longer exist", summary.missing_files),
                  EDITOR_NOTIFY_WARN);
    }
    // Reported rather than silent so `:wsrestore` says what it did, and so
    // a startup that fell back to the default layout for everything is
    // distinguishable from one that genuinely came back.
    if (summary.restored_layouts > 0) {
        Str head = str_printf("Restored %d workspace layout(s) from ", summary.restored_layouts);
        e3_set_status(e, E3_CAT(E3_SV(head), E3_SV(path)));
        str_free(&head);
    }
    str_free(&path);
    return summary.any;
#endif
}

void ed_tick_workspace_persistence(EditorState *e, double now) { editor_view_tick_workspace_persistence(e, now); }

// --- Pane layout --------------------------------------------------------------

VisibleSplitChildrenList VisibleSplitChildren(const SplitNode *node) {
    VisibleSplitChildrenList visible = ARRAY_INIT;
    editor_split_visible_children(node, &visible);
    return visible;
}

void ed_compute_rects(EditorState *e, const SplitNode *node, float x0, float y0, float x1, float y1,
                      PaneRectList *out) {
    (void)e;
    PaneRectList rects = ARRAY_INIT;
    editor_split_compute_rects(node, x0, y0, x1, y1, &rects);
    for (size_t i = 0; i < rects.len; i++) array_push(out, rects.items[i]);
    array_free(&rects);
}

int ed_find_neighbor_pane_id(EditorState *e, int from_pane_id, StrView direction) {
    return editor_tab_find_neighbor(ed_active_tab_2(e), from_pane_id, direction);
}

static bool e3_int_list_find(const EdIntList *l, int v, size_t *index) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i] == v) {
            *index = i;
            return true;
        }
    }
    return false;
}

void ed_navigate_pane_direction(EditorState *e, StrView direction) {
    if (e->float_node_) ed_close_float_pane(e, false);
    if (e->mode_ == EDITOR_MODE_SIDEBAR) {
        const SidebarInstance *sb = ed_find_sidebar(e, e->focused_sidebar_id_);
        if (!sb) return;
        const StrView pos = str_view(&sb->position);
        bool into_panes = (sv_eq(pos, SV_LIT("left")) && sv_eq(direction, SV_LIT("right"))) ||
                          (sv_eq(pos, SV_LIT("right")) && sv_eq(direction, SV_LIT("left")));
        if (into_panes) {
            ed_restore_from_overlay(e);
            return;
        }
        // Up/down inside a left/right dock walks the vertical stack of
        // sidebars sharing that edge (DrawSidebars merges them into one
        // column; OpenSidebarIdsOn's order is top-to-bottom there). A
        // no-op at either end of the stack.
        if ((sv_eq(pos, SV_LIT("left")) || sv_eq(pos, SV_LIT("right"))) &&
            (sv_eq(direction, SV_LIT("up")) || sv_eq(direction, SV_LIT("down")))) {
            EdIntList ids = ed_open_sidebar_ids_on(e, pos);
            size_t at = 0;
            if (!e3_int_list_find(&ids, sb->id, &at)) {
                array_free(&ids);
                return;
            }
            const int index = (int)at + (sv_eq(direction, SV_LIT("down")) ? 1 : -1);
            if (index >= 0 && index < (int)ids.len) ed_open_sidebar(e, ids.items[(size_t)index], true);
            array_free(&ids);
            return;
        }
        // Pressing further *outward* -- away from the pane tree, into the
        // screen edge the sidebar is already docked against -- has nowhere
        // left to navigate, so this is a no-op. Resizing that edge is
        // mod1+Shift+hjkl's job (ResizeActivePane's own Mode::Sidebar
        // branch) exclusively -- bare mod1+hjkl must stay navigate-only,
        // matching the same convention used everywhere else in the pane
        // tree, so it must NOT also fall through to ResizeActivePane here.
        return;
    }

    Tab *tab = ed_active_tab(e);
    int id = ed_find_neighbor_pane_id(e, tab->active_pane_id, direction);
    if (id >= 0) {
        tab->active_pane_id = id;
        // mod1+hjkl (this function's only caller) is checked globally
        // before mode dispatch, so it can fire while Mode::Terminal is
        // mid-forwarding-keystrokes-to-a-child-process -- unlike every
        // other mode, leaving stray keys typed afterward to leak into
        // whatever pane focus lands on next would be a real bug (they'd
        // go to a live shell/program the user no longer meant to be
        // typing into), not just a UX quirk. Drop back to Normal the
        // moment focus actually moves to a different pane.
        if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    if (!sv_eq(direction, SV_LIT("left")) && !sv_eq(direction, SV_LIT("right"))) return;
    // No neighbor pane that way -- step into an open sidebar docked on the
    // same edge instead, if there is one. Same-edge sidebars all share one
    // merged column (DrawSidebars), so every one of them is equally
    // adjacent to the pane content: prefer the one that had focus last
    // (mod1+hjkl out of a sidebar leaves focused_sidebar_id_ set for
    // exactly this round trip), else the topmost of the stack.
    EdIntList ids = ed_open_sidebar_ids_on(e, direction);
    if (ids.len == 0) {
        array_free(&ids);
        return;
    }
    int target_id = ids.items[0];
    size_t at = 0;
    if (e3_int_list_find(&ids, e->focused_sidebar_id_, &at)) target_id = e->focused_sidebar_id_;
    array_free(&ids);
    ed_open_sidebar(e, target_id, true);
}

bool ed_find_path_to_pane(EditorState *e, SplitNode *node, int pane_id, EdSplitPath *path) {
    if (node->dir == SPLIT_LEAF) return node->pane.id == pane_id;
    for (size_t i = 0; i < node->children.len; i++) {
        if (ed_find_path_to_pane(e, node->children.items[i], pane_id, path)) {
            EdSplitPathStep step = {node, (int)i};
            array_push(path, step);
            return true;
        }
    }
    return false;
}

void ed_ensure_shares(SplitNode *node) {
    if (node->shares.len == node->children.len) return;
    const float share = 1.0f / (float)node->children.len;
    array_clear(&node->shares);
    for (size_t i = 0; i < node->children.len; i++) array_push(&node->shares, share);
}

static float e3_clampf(float v, float lo, float hi) { return v < lo ? lo : (hi < v ? hi : v); }

/**
 * @brief Grows or shrinks a sidebar's fixed size along its dock edge, in response to a resize direction.
 * @param sb The sidebar instance to resize (no-op if null).
 * @param dir The resize direction ("left"/"right"/"up"/"down"); only the axis matching the sidebar's own dock edge has any effect.
 */
static void e3_resize_sidebar(SidebarInstance *sb, StrView dir) {
    if (!sb) return;
    enum { kSidebarResizeStep = 4, kSidebarMinSize = 10 };
    int delta = 0;
    const StrView pos = str_view(&sb->position);
    if (sv_eq(pos, SV_LIT("left"))) {
        if (sv_eq(dir, SV_LIT("right"))) delta = kSidebarResizeStep;
        else if (sv_eq(dir, SV_LIT("left"))) delta = -kSidebarResizeStep;
    } else if (sv_eq(pos, SV_LIT("right"))) {
        if (sv_eq(dir, SV_LIT("left"))) delta = kSidebarResizeStep;
        else if (sv_eq(dir, SV_LIT("right"))) delta = -kSidebarResizeStep;
    } else if (sv_eq(pos, SV_LIT("top"))) {
        if (sv_eq(dir, SV_LIT("down"))) delta = kSidebarResizeStep;
        else if (sv_eq(dir, SV_LIT("up"))) delta = -kSidebarResizeStep;
    } else if (sv_eq(pos, SV_LIT("bottom"))) {
        if (sv_eq(dir, SV_LIT("up"))) delta = kSidebarResizeStep;
        else if (sv_eq(dir, SV_LIT("down"))) delta = -kSidebarResizeStep;
    }
    const int size = sb->size + delta;
    sb->size = size < kSidebarMinSize ? kSidebarMinSize : size;
}

void ed_resize_active_pane(EditorState *e, StrView direction, float step) {
    // Shared by both the Mode::Sidebar branch (a focused sidebar isn't a
    // node in the split tree, so it can't go through FindPathToPane/
    // EnsureShares below) and the pane-tree branch's own "nothing to
    // negotiate space with" fallback further down -- growing/shrinking a
    // sidebar's fixed cell size directly, only on the axis matching its own
    // dock edge (a no-op if `direction` doesn't match either edge of that
    // axis): e3_resize_sidebar.
    if (e->mode_ == EDITOR_MODE_SIDEBAR) {
        SidebarInstance *sb = ed_find_sidebar_mut(e, e->focused_sidebar_id_);
        if (!sb) return;
        // Up/down on a left/right-docked sidebar moves the divider between
        // it and its stack neighbor (same-edge sidebars share one column,
        // split vertically by stack_share) -- grows against the one below
        // it if there is one, else shrinks against the one above, the same
        // convention the pane-tree branch below uses between siblings.
        const StrView pos = str_view(&sb->position);
        if ((sv_eq(pos, SV_LIT("left")) || sv_eq(pos, SV_LIT("right"))) &&
            (sv_eq(direction, SV_LIT("up")) || sv_eq(direction, SV_LIT("down")))) {
            EdIntList ids = ed_open_sidebar_ids_on(e, pos);
            size_t at = 0;
            if (!e3_int_list_find(&ids, sb->id, &at) || ids.len < 2) {
                array_free(&ids);
                return;
            }
            const int index = (int)at;
            const bool has_next = index + 1 < (int)ids.len;
            const int other = has_next ? index + 1 : index - 1;
            const bool grow = has_next ? sv_eq(direction, SV_LIT("down")) : sv_eq(direction, SV_LIT("up"));
            const int upper = index < other ? index : other, lower = index < other ? other : index;
            const SidebarInstance *u = ed_find_sidebar(e, ids.items[(size_t)upper]);
            const SidebarInstance *l = ed_find_sidebar(e, ids.items[(size_t)lower]);
            array_free(&ids);
            const float total = u->stack_share + l->stack_share;
            const float frac = total > 0.0f ? u->stack_share / total : 0.5f;
            const float kStackResizeStep = 0.05f;
            // Growing the focused sidebar moves the divider down when it's
            // the upper one, up when it's the lower one.
            const float delta = ((index == upper) == grow) ? kStackResizeStep : -kStackResizeStep;
            ed_set_sidebar_stack_shares(e, u->id, l->id, frac + delta);
            return;
        }
        e3_resize_sidebar(sb, direction);
        ed_set_sidebar_size(e, sb->id, sb->size);  // propagates to the rest of the dock
        return;
    }

    if (step <= 0.0f) step = kDefaultResizeStep;
    bool wants_columns = sv_eq(direction, SV_LIT("left")) || sv_eq(direction, SV_LIT("right"));
    bool wants_rows = sv_eq(direction, SV_LIT("up")) || sv_eq(direction, SV_LIT("down"));
    if (!wants_columns && !wants_rows) return;
    SplitDir want_dir = wants_columns ? SPLIT_VERTICAL : SPLIT_HORIZONTAL;

    Tab *tab = ed_active_tab(e);
    EdSplitPath path = ARRAY_INIT;  // leaf-to-root order (see FindPathToPane)
    if (ed_find_path_to_pane(e, tab->root, tab->active_pane_id, &path)) {
        for (size_t s = 0; s < path.len; s++) {
            SplitNode *node = path.items[s].first;
            const int child_index = path.items[s].second;
            if (node->dir != want_dir || node->children.len < 2) continue;
            ed_ensure_shares(node);
            int n = (int)node->children.len;
            bool has_next = child_index + 1 < n;
            bool has_prev = child_index > 0;
            // "right"/"down" push the active child's far edge further that
            // way (growing it) when it has a next sibling to push into;
            // "left"/"up" retract that same edge (shrinking it). With no
            // next sibling, the roles flip against the previous one
            // instead -- see ResizeActivePane's header.
            bool towards_next = sv_eq(direction, SV_LIT("right")) || sv_eq(direction, SV_LIT("down"));
            int other_index;
            bool grow;
            if (has_next) {
                other_index = child_index + 1;
                grow = towards_next;
            } else if (has_prev) {
                other_index = child_index - 1;
                grow = !towards_next;
            } else {
                break;  // alone on this axis -- fall through to the sidebar check below
            }

            float delta = grow ? step : -step;
            delta = e3_clampf(delta, kMinPaneShare - node->shares.items[(size_t)child_index],
                              node->shares.items[(size_t)other_index] - kMinPaneShare);
            node->shares.items[(size_t)child_index] += delta;
            node->shares.items[(size_t)other_index] -= delta;
            array_free(&path);
            return;
        }
    }
    array_free(&path);

    // No sibling pane to negotiate space with on this axis (a lone unsplit
    // pane is the common case, same as the user's report -- "only one pane
    // to its right"), so there's nowhere in the split tree for this resize
    // to go. Treat any open sidebar docked on this same axis (both edges,
    // not just the one `direction` points at -- unlike
    // NavigatePaneDirection's own "step into a sidebar" fallback, which
    // only cares about the edge being moved *towards*) as if it were just
    // another pane to negotiate space with: resize_sidebar's own
    // direction-vs-position sign logic (identical to the Mode::Sidebar
    // branch above) already does the right thing for either edge --
    // e.g. with only a left-docked file tree open, "left" shrinks it and
    // "right" grows it, matching the same h-shrinks-the-left-side/
    // l-grows-the-left-side convention the pane-tree branch above already
    // uses between two ordinary panes.
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        SidebarInstance *sb = &e->sidebars_.items[i];
        if (!sb->open) continue;
        const StrView pos = str_view(&sb->position);
        bool on_axis = wants_columns ? (sv_eq(pos, SV_LIT("left")) || sv_eq(pos, SV_LIT("right")))
                                     : (sv_eq(pos, SV_LIT("top")) || sv_eq(pos, SV_LIT("bottom")));
        if (on_axis) e3_resize_sidebar(sb, direction);
    }
}

// The split tree's shape: directions, child counts and leaf pane ids, in
// pre-order -- two trees with the same signature have `shares` vectors
// that mean the same thing node for node.
static void e3_layout_signature(const SplitNode *node, Str *out) {
    if (node->dir == SPLIT_LEAF) {
        str_appendf(out, "L%d,", node->pane.id);
        return;
    }
    str_append(out, node->dir == SPLIT_HORIZONTAL ? SV_LIT("H(") : SV_LIT("V("));
    for (size_t i = 0; i < node->children.len; i++) e3_layout_signature(node->children.items[i], out);
    str_append(out, SV_LIT(")"));
}

bool ed_is_pane_maximized(EditorState *e) { return ed_active_tab_2(e)->maximized_pane_id >= 0; }

typedef ARRAY(Pane *) E3PanePtrList;

static void e3_collect_leaf_panes(SplitNode *node, E3PanePtrList *out) {
    if (node->dir == SPLIT_LEAF) {
        array_push(out, &node->pane);
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) e3_collect_leaf_panes(node->children.items[i], out);
}

// ForEachTab: every tab in every workspace of every project --
// ToggleAllSidebars' hidden state is editor-wide, so switching tab or
// workspace while sidebars are hidden doesn't bring another tab's back.
#define E3_FOR_EACH_TAB(e, tab_var)                                                        \
    for (size_t e3_p = 0; e3_p < (e)->projects_.len; e3_p++)                                \
        for (size_t e3_w = 0; e3_w < (e)->projects_.items[e3_p].workspaces.len; e3_w++)    \
            for (size_t e3_t = 0; e3_t < (e)->projects_.items[e3_p].workspaces.items[e3_w].tabs.len; e3_t++) \
                for (Tab *tab_var = &(e)->projects_.items[e3_p].workspaces.items[e3_w].tabs.items[e3_t]; tab_var; \
                     tab_var = NULL)

bool ed_toggle_all_sidebars(EditorState *e) {
    // Every hidden sidebar may since have been reopened one by one
    // (RevealActivePaneIfHidden); then there is nothing left to show and
    // this press should hide them again rather than do nothing.
    if (e->sidebars_hidden_ && e->sidebars_hidden_docked_.len == 0) {
        bool any_hidden = false;
        E3_FOR_EACH_TAB(e, tab) {
            E3PanePtrList leaves = ARRAY_INIT;
            if (tab->root) e3_collect_leaf_panes(tab->root, &leaves);
            for (size_t i = 0; i < leaves.len; i++) any_hidden = any_hidden || leaves.items[i]->hidden;
            array_free(&leaves);
        }
        if (!any_hidden) e->sidebars_hidden_ = false;
    }
    if (e->sidebars_hidden_) {
        E3_FOR_EACH_TAB(e, tab) {
            E3PanePtrList leaves = ARRAY_INIT;
            if (tab->root) e3_collect_leaf_panes(tab->root, &leaves);
            for (size_t i = 0; i < leaves.len; i++) leaves.items[i]->hidden = false;
            array_free(&leaves);
        }
        for (size_t i = 0; i < e->sidebars_hidden_docked_.len; i++)
            ed_open_sidebar(e, e->sidebars_hidden_docked_.items[i], false);
        array_clear(&e->sidebars_hidden_docked_);
        e->sidebars_hidden_ = false;
        return true;
    }
    bool hid_any = false;
    E3_FOR_EACH_TAB(e, tab) {
        if (!tab->root) continue;
        E3PanePtrList leaves = ARRAY_INIT;
        e3_collect_leaf_panes(tab->root, &leaves);
        E3PanePtrList sidebars = ARRAY_INIT;
        for (size_t i = 0; i < leaves.len; i++) {
            Pane *pane = leaves.items[i];
            if (!pane->hidden && ed_is_navigator_pane_buffer(e, pane->buffer_id)) array_push(&sidebars, pane);
        }
        // Leave a tab that is nothing but sidebars alone: hiding them all
        // would leave the tab blank with nowhere for the cursor to be.
        if (sidebars.len == 0 || sidebars.len == leaves.len) {
            array_free(&sidebars);
            array_free(&leaves);
            continue;
        }
        for (size_t i = 0; i < sidebars.len; i++) sidebars.items[i]->hidden = true;
        hid_any = true;
        // The cursor can't stay in a pane that's no longer drawn: move it
        // to the first visible one (RevealActivePaneIfHidden would
        // otherwise just show the pane again).
        const SplitNode *active = ed_find_node(e, tab->root, tab->active_pane_id);
        if (active && active->pane.hidden) {
            for (size_t i = 0; i < leaves.len; i++) {
                if (!leaves.items[i]->hidden) {
                    tab->active_pane_id = leaves.items[i]->id;
                    break;
                }
            }
        }
        array_free(&sidebars);
        array_free(&leaves);
    }
    for (size_t i = 0; i < e->sidebars_.len; i++) {
        const SidebarInstance *sb = &e->sidebars_.items[i];
        if (sb->open && !sb->popout_only) array_push(&e->sidebars_hidden_docked_, sb->id);
    }
    for (size_t i = 0; i < e->sidebars_hidden_docked_.len; i++) ed_close_sidebar(e, e->sidebars_hidden_docked_.items[i]);
    if (!hid_any && e->sidebars_hidden_docked_.len == 0) return false;
    e->sidebars_hidden_ = true;
    ed_sync_mode_to_active_pane_buffer(e);
    return true;
}

void ed_reveal_active_pane_if_hidden(EditorState *e) {
    Tab *tab = ed_active_tab(e);
    if (!tab->root) return;
    SplitNode *node = ed_find_node(e, tab->root, tab->active_pane_id);
    if (node && node->pane.hidden) node->pane.hidden = false;
}

void ed_toggle_pane_maximize(EditorState *e) {
    Tab *tab = ed_active_tab(e);
    if (!tab->root) return;
    Str signature = STR_INIT;
    e3_layout_signature(tab->root, &signature);
    if (tab->maximized_pane_id >= 0) {
        if (!sv_eq(str_view(&signature), str_view(&tab->maximize_signature))) {
            // Panes were split/closed while maximized: the saved sizes no
            // longer fit this tree -- forget them rather than misapply.
            tab->maximized_pane_id = -1;
            editor_tab_clear_saved_shares(tab);
            ed_set_status_message(e, SV_LIT("Layout changed since maximizing -- nothing to restore"));
            str_free(&signature);
            return;
        }
        if (tab->maximized_pane_id == tab->active_pane_id) {
            editor_tab_restore_shares(tab);
            tab->maximized_pane_id = -1;
            editor_tab_clear_saved_shares(tab);
            str_free(&signature);
            return;
        }
        // Another pane: maximize it instead, keeping the original layout.
    } else {
        editor_tab_snapshot_shares(tab);
        str_set(&tab->maximize_signature, str_view(&signature));
    }
    str_free(&signature);
    EdSplitPath path = ARRAY_INIT;  // leaf-to-root
    if (!ed_find_path_to_pane(e, tab->root, tab->active_pane_id, &path) || path.len == 0) {
        array_free(&path);
        ed_set_status_message(e, SV_LIT("Only one pane -- nothing to maximize"));
        tab->maximized_pane_id = -1;
        editor_tab_clear_saved_shares(tab);
        return;
    }
    for (size_t s = 0; s < path.len; s++) {
        SplitNode *node = path.items[s].first;
        const int child_index = path.items[s].second;
        const size_t n = node->children.len;
        array_clear(&node->shares);
        for (size_t i = 0; i < n; i++) array_push(&node->shares, kMinPaneShare);
        const float rest = 1.0f - kMinPaneShare * (float)(n - 1);
        node->shares.items[(size_t)child_index] = kMinPaneShare < rest ? rest : kMinPaneShare;
    }
    array_free(&path);
    tab->maximized_pane_id = tab->active_pane_id;
}

void ed_set_active_pane_share(EditorState *e, float fraction) {
    fraction = e3_clampf(fraction, kMinPaneShare, 1.0f - kMinPaneShare);
    Tab *tab = ed_active_tab(e);
    EdSplitPath path = ARRAY_INIT;  // leaf-to-root order (see FindPathToPane)
    if (!ed_find_path_to_pane(e, tab->root, tab->active_pane_id, &path) || path.len == 0) {
        array_free(&path);
        return;
    }
    SplitNode *node = path.items[0].first;  // immediate parent
    const int child_index = path.items[0].second;
    array_free(&path);
    if (node->children.len != 2) return;
    ed_ensure_shares(node);
    int other_index = 1 - child_index;
    node->shares.items[(size_t)child_index] = fraction;
    node->shares.items[(size_t)other_index] = 1.0f - fraction;
}

void ed_focus_pane_by_id(EditorState *e, int pane_id) {
    // The float's own header buttons/body focus it by id: it already has
    // focus, nothing to do. Any other pane means leaving the float.
    if (e->float_node_) {
        if (pane_id == e->float_node_->pane.id) return;
        ed_close_float_pane(e, false);
    }
    Tab *tab = ed_active_tab(e);
    if (!ed_find_node(e, tab->root, pane_id)) return;
    tab->active_pane_id = pane_id;
    // Mirrors NavigatePaneDirection's own same guard: focus genuinely
    // moving to a different pane must drop Terminal mode's keystroke-
    // forwarding, or stray keys typed afterward would leak into a live
    // shell/program the user no longer meant to be typing into.
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    // Clicking into a pane while a sidebar has focus is the mouse
    // equivalent of NavigatePaneDirection's into_panes branch -- leave
    // the overlay the same way (RestoreFromOverlay), not just Sidebar
    // mode's own bookkeeping, since overlay_previous_mode_ may itself be
    // something other than Normal (e.g. Insert, resumed below via
    // SyncModeToActivePaneBuffer as usual).
    if (e->mode_ == EDITOR_MODE_SIDEBAR) ed_restore_from_overlay(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

bool ed_focus_pane_by_id_for_lua(EditorState *e, int pane_id) {
    if (!ed_find_node(e, ed_active_tab(e)->root, pane_id)) return false;
    ed_focus_pane_by_id(e, pane_id);
    return true;
}

static bool e3_buffer_tabs_find(const PaneBufferTabs *l, int v, size_t *index) {
    for (size_t i = 0; i < l->len; i++) {
        if (l->items[i] == v) {
            *index = i;
            return true;
        }
    }
    return false;
}

// Removes buffer_id from source_pane_id's own buffer_tabs (erasing at the
// tab's own index -- a drag can start from any chip, not just the pane's
// currently-active one -- and fixing up buffer_tab_index/buffer_id the
// same way PaneMoveBufferTabToNeighbor does), then ClosePane()s the
// source pane if that was its last tab. Shared by MoveBufferTabToPane and
// SplitPaneWithBufferTab, both of which need this exact removal+fixup
// before touching the destination side. Returns false (nothing removed,
// nothing to do) if buffer_id isn't actually one of source's tabs.
bool ed_remove_buffer_tab_from_pane(EditorState *e, int source_pane_id, int buffer_id) {
    Tab *tab = ed_active_tab(e);
    SplitNode *src_node = ed_find_node(e, tab->root, source_pane_id);
    if (!src_node) return false;
    Pane *src = &src_node->pane;
    ed_ensure_buffer_tab_seeded(e, src);
    size_t at = 0;
    if (!e3_buffer_tabs_find(&src->buffer_tabs, buffer_id, &at)) return false;
    int removed_index = (int)at;
    bool was_active_tab = (removed_index == src->buffer_tab_index);
    bool was_last_tab = src->buffer_tabs.len <= 1;
    array_remove(&src->buffer_tabs, at);
    if (src->buffer_tabs.len != 0) {
        if (was_active_tab) {
            if (src->buffer_tab_index >= (int)src->buffer_tabs.len) {
                src->buffer_tab_index = (int)src->buffer_tabs.len - 1;
            }
            src->buffer_id = src->buffer_tabs.items[(size_t)src->buffer_tab_index];
            ed_clamp_cursor(e);
        } else if (removed_index < src->buffer_tab_index) {
            src->buffer_tab_index--;  // shift left to keep pointing at the same still-active tab
        }
    }
    if (was_last_tab) {
        tab->active_pane_id = source_pane_id;
        ed_close_pane(e);  // restructures the tree -- any raw SplitNode* obtained before this call is no longer trustworthy
    }
    return true;
}

void ed_move_buffer_tab_to_pane(EditorState *e, int source_pane_id, int buffer_id, int dest_pane_id) {
    if (source_pane_id == dest_pane_id) return;
    if (!ed_remove_buffer_tab_from_pane(e, source_pane_id, buffer_id)) return;

    Tab *tab = ed_active_tab(e);
    // Re-found *after* RemoveBufferTabFromPane, never reused from before
    // it -- ClosePane() may have restructured the tree.
    SplitNode *dst_node = ed_find_node(e, tab->root, dest_pane_id);
    if (!dst_node) return;
    Pane *dst = &dst_node->pane;
    ed_ensure_buffer_tab_seeded(e, dst);
    array_insert(&dst->buffer_tabs, (size_t)(dst->buffer_tab_index + 1), buffer_id);
    dst->buffer_tab_index++;
    dst->buffer_id = buffer_id;
    tab->active_pane_id = dest_pane_id;
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_split_pane_with_buffer_tab(EditorState *e, int source_pane_id, int buffer_id, int dest_pane_id, SplitDir dir,
                                   bool before) {
    // Unlike MoveBufferTabToPane, source_pane_id == dest_pane_id is a real
    // case here, not a no-op to guard against: dragging a chip out to an
    // edge zone of its own pane (dropping it back in the pane's center is
    // still the merge-into-self no-op MoveBufferTabToPane skips) means
    // "split this pane, keep my other tabs on one side, this tab on the
    // other" -- RemoveBufferTabFromPane below leaves the remaining tabs
    // behind in dst_node->pane (re-found afterward, same as the cross-pane
    // case), which is exactly the "existing_pane" this function already
    // moves into its own leaf below.
    if (!ed_remove_buffer_tab_from_pane(e, source_pane_id, buffer_id)) return;

    Tab *tab = ed_active_tab(e);
    // Re-found *after* RemoveBufferTabFromPane, same reasoning as
    // MoveBufferTabToPane above.
    SplitNode *dst_node = ed_find_node(e, tab->root, dest_pane_id);
    if (!dst_node) return;

    const int new_pane_id = e->next_pane_id_++;
    editor_split_leaf(dst_node, dir, new_pane_id, buffer_id, false, true, before);
    tab->active_pane_id = new_pane_id;
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_open_file_in_pane(EditorState *e, int dest_pane_id, StrView path, bool split, SplitDir dir, bool before) {
    if (path.len == 0) return;
    Tab *tab = ed_active_tab(e);
    SplitNode *dst_node = ed_find_node(e, tab->root, dest_pane_id);
    if (!dst_node) return;
    if (!split) {
        ed_focus_pane_by_id(e, dest_pane_id);
        ed_load_file(e, path, false);
        return;
    }
    // Same tree surgery as SplitPaneWithBufferTab, except the new leaf
    // starts on a throwaway empty buffer that LoadFile then replaces (and
    // which is retired below so it doesn't linger as a stray [No Name]).
    const int placeholder = ed_create_empty_buffer(e);
    const int new_pane_id = e->next_pane_id_++;
    editor_split_leaf(dst_node, dir, new_pane_id, placeholder, false, true, before);
    ed_focus_pane_by_id(e, new_pane_id);
    ed_load_file(e, path, false);
    Pane *pane = ed_cur_pane(e);
    if (pane->buffer_id != placeholder) {
        ed_buffer_at(e, (size_t)placeholder)->deleted = true;
        e3_buffer_tabs_remove_all(&pane->buffer_tabs, placeholder);
        ed_ensure_buffer_tab_seeded(e, pane);
    }
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

bool ed_is_navigator_pane_buffer(EditorState *e, int buffer_id) {
    return ed_sidebar_id_for_pane_buffer(e, buffer_id) != 0 || ed_buffer_has_drag_resolver(e, buffer_id);
}

void ed_open_file_to_right(EditorState *e, StrView path, int keep_buffer) {
    const int active = ed_active_pane_id(e);
    const int right = ed_find_neighbor_pane_id(e, active, SV_LIT("right"));
    const SplitNode *node = right < 0 ? NULL : ed_find_node(e, ed_active_tab(e)->root, right);
    if (node && node->pane.buffer_id != keep_buffer && !ed_is_navigator_pane_buffer(e, node->pane.buffer_id)) {
        ed_open_file_in_pane(e, right, path, false, SPLIT_VERTICAL, false);
    } else {
        ed_open_file_in_pane(e, active, path, true, SPLIT_VERTICAL, false);
    }
}

void ed_open_buffer_in_pane(EditorState *e, int dest_pane_id, int buffer_id, bool split, SplitDir dir, bool before) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return;
    if (ed_buffer_at(e, (size_t)buffer_id)->deleted) return;
    Tab *tab = ed_active_tab(e);
    SplitNode *dst_node = ed_find_node(e, tab->root, dest_pane_id);
    if (!dst_node) return;
    if (!split) {
        // MoveBufferTabToPane's destination half exactly, minus the
        // RemoveBufferTabFromPane that precedes it there: a sidebar row is
        // not a tab, so nothing is being moved *out* of anywhere. Showing
        // a buffer the pane already has a tab for just selects that tab
        // rather than listing it twice.
        Pane *dst = &dst_node->pane;
        ed_ensure_buffer_tab_seeded(e, dst);
        size_t at = 0;
        if (!e3_buffer_tabs_find(&dst->buffer_tabs, buffer_id, &at)) {
            array_insert(&dst->buffer_tabs, (size_t)(dst->buffer_tab_index + 1), buffer_id);
            dst->buffer_tab_index++;
        } else {
            dst->buffer_tab_index = (int)at;
        }
        dst->buffer_id = buffer_id;
        tab->active_pane_id = dest_pane_id;
        ed_clamp_cursor(e);
        ed_sync_mode_to_active_pane_buffer(e);
        return;
    }
    // Same tree surgery as OpenFileInPane above, except the new leaf can
    // start on the real buffer straight away -- there's no LoadFile to
    // route through, hence no throwaway placeholder buffer to retire.
    const int new_pane_id = e->next_pane_id_++;
    editor_split_leaf(dst_node, dir, new_pane_id, buffer_id, false, true, before);
    ed_focus_pane_by_id(e, new_pane_id);
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

int ed_open_buffer_beside(EditorState *e, int buffer_id, StrView direction) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return -1;
    if (ed_buffer_at(e, (size_t)buffer_id)->deleted) return -1;
    const int active = ed_active_tab(e)->active_pane_id;
    // Focused in an ordinary document pane (which is what a *docked*
    // sidebar's rows activate against -- CurPane() is still the last real
    // pane there, mode_ == Mode::Sidebar or not): open right here, the
    // plain mep.buffer_switch behavior.
    if (!ed_is_navigator_pane_buffer(e, ed_cur_pane(e)->buffer_id)) {
        ed_open_buffer_in_pane(e, active, buffer_id, false, SPLIT_VERTICAL, false);
        return active;
    }
    // Otherwise walk outward in `direction` past any further navigators
    // (Buffers commonly sits in a left column stacked with the file tree
    // and git status), bounded by the pane count so a cycle can't spin.
    EdIntList leaves = ARRAY_INIT;
    ed_collect_leaves(e, ed_active_tab(e)->root, &leaves);
    int target = ed_find_neighbor_pane_id(e, active, direction);
    for (size_t hops = 0; target >= 0 && hops < leaves.len; hops++) {
        const SplitNode *node = ed_find_node(e, ed_active_tab(e)->root, target);
        if (!node || !ed_is_navigator_pane_buffer(e, node->pane.buffer_id)) break;
        target = ed_find_neighbor_pane_id(e, target, direction);
    }
    array_free(&leaves);
    if (target >= 0) {
        ed_open_buffer_in_pane(e, target, buffer_id, false, SPLIT_VERTICAL, false);
        return target;
    }
    // Nothing but navigators that way: make a document pane there.
    const bool horizontal = sv_eq(direction, SV_LIT("left")) || sv_eq(direction, SV_LIT("right"));
    ed_open_buffer_in_pane(e, active, buffer_id, true, horizontal ? SPLIT_VERTICAL : SPLIT_HORIZONTAL,
                           sv_eq(direction, SV_LIT("left")) || sv_eq(direction, SV_LIT("up")));
    return ed_active_tab(e)->active_pane_id;
}

void ed_set_pane_border_share(EditorState *e, SplitNode *node, int child_index, float new_share) {
    (void)e;
    if (!node || child_index < 0 || child_index + 1 >= (int)node->children.len) return;
    ed_ensure_shares(node);
    float pair_total = node->shares.items[(size_t)child_index] + node->shares.items[(size_t)child_index + 1];
    new_share = e3_clampf(new_share, kMinPaneShare, pair_total - kMinPaneShare);
    node->shares.items[(size_t)child_index] = new_share;
    node->shares.items[(size_t)child_index + 1] = pair_total - new_share;
}

float ed_pane_border_pair_total(EditorState *e, SplitNode *node, int child_index) {
    (void)e;
    if (!node || child_index < 0 || child_index + 1 >= (int)node->children.len) return 0.0f;
    ed_ensure_shares(node);
    return node->shares.items[(size_t)child_index] + node->shares.items[(size_t)child_index + 1];
}
