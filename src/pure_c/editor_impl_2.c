// Pure-C core (plans/PURE_C_SPRINT_PLAN.md S3), slice E2 of src/editor.cpp
// (its lines 1750-3170): buffer/pane/tab plumbing, the dashboard/scratch/zen
// code, the video/spreadsheet section, the floating editable pane and the
// window tiling-manager layer (split trees).

#include "editor.h"
#include "editor_helpers.h"

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_cad.h"
#include "editor_imgedit.h"
#include "editor_layout_state.h"
#include "editor_music.h"
#include "editor_pdf.h"
#include "editor_term.h"
#include "editor_video.h"
#include "editor_youtube_state.h"
#include "gfx/platform.h"
#include "html_doc.h"
#include "image_doc.h"
#include "job.h"
#include "lua_env.h"
#include "mov_container.h"
#include "office_doc.h"
#include "pdf_doc.h"
#include "sheet_doc.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
// The Deno bridge's file reader (also declared in editor_helpers.h).
char *mep_js_read_file(const char *path_ptr);
#endif

static int imax(int a, int b) { return a > b ? a : b; }
static int imin(int a, int b) { return a < b ? a : b; }

// new SplitNode (SplitNode::SplitNode: a Leaf with a default Pane).
static SplitNode *split_node_new(void) {
    SplitNode *node = xmalloc(sizeof *node);
    *node = (SplitNode){.dir = SPLIT_LEAF};
    editor_pane_init(&node->pane);
    return node;
}

// delete node (~SplitNode, then ~Pane).
static void split_node_delete(SplitNode *node) {
    if (!node) return;
    editor_split_clear_children(node);
    editor_pane_free(&node->pane);
    free(node);
}

// std::find over a pane's buffer_tabs: the index, or len when absent.
static size_t buffer_tabs_find(const PaneBufferTabs *tabs, int buffer_id) {
    for (size_t i = 0; i < tabs->len; i++) {
        if (tabs->items[i] == buffer_id) return i;
    }
    return tabs->len;
}

// p.buffer_tabs = {buffer_id}
static void buffer_tabs_set_one(PaneBufferTabs *tabs, int buffer_id) {
    array_clear(tabs);
    array_push(tabs, buffer_id);
}

// --- Buffer/pane/tab plumbing ----------------------------------------------

// An open floating pane (OpenFloatPane) holds the cursor: it is "the
// current pane" for every editing path without touching the tab's own
// active_pane_id, which is what focus returns to once it closes.
Pane *ed_cur_pane(EditorState *e) {
    if (e->float_node_) return &e->float_node_->pane;
    Tab *tab = ed_active_tab(e);
    SplitNode *node = ed_find_node(e, tab->root, tab->active_pane_id);
    return &node->pane;
}

const Pane *ed_cur_pane_2(EditorState *e) {
    if (e->float_node_) return &e->float_node_->pane;
    const Tab *tab = ed_active_tab_2(e);
    const SplitNode *node = ed_find_node(e, tab->root, tab->active_pane_id);
    return &node->pane;
}

SplitNode *ed_find_node(EditorState *e, SplitNode *node, int pane_id) {
    (void)e;
    return editor_split_find(node, pane_id);
}

void ed_collect_leaves(EditorState *e, const SplitNode *node, EdIntList *ids) {
    if (node->dir == SPLIT_LEAF) {
        array_push(ids, node->pane.id);
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) ed_collect_leaves(e, node->children.items[i], ids);
}

void ed_collect_leaf_buffers(EditorState *e, const SplitNode *node, EdIntList *ids) {
    if (node->dir == SPLIT_LEAF) {
        array_push(ids, node->pane.buffer_id);
        return;
    }
    for (size_t i = 0; i < node->children.len; i++) ed_collect_leaf_buffers(e, node->children.items[i], ids);
}

EdIntList ed_pane_buffers_in_active_tab(EditorState *e) {
    EdIntList ids = ARRAY_INIT;
    ed_collect_leaf_buffers(e, ed_active_tab_2(e)->root, &ids);
    return ids;
}

int ed_find_pane_id_for_buffer(EditorState *e, const SplitNode *node, int buffer_id) {
    (void)e;
    return editor_split_find_buffer(node, buffer_id);
}

bool ed_focus_pane_showing_buffer(EditorState *e, int buffer_id) {
    Tab *tab = ed_active_tab(e);
    int pane_id = ed_find_pane_id_for_buffer(e, tab->root, buffer_id);
    if (pane_id < 0) return false;
    tab->active_pane_id = pane_id;
    // Same "leaving a live terminal's keystroke-forwarding mode behind
    // when focus actually moves" rule as NavigatePaneDirection's own.
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
    return true;
}

// Leaf whose visible buffer *or* any hidden buffer tab is `buffer_id`;
// `*tab_index` (into pane.buffer_tabs) tells the caller which, so it can
// bring a hidden tab to the front. Visible-match-first would be nicer in
// a tie, but a buffer is only ever in one pane per tab in practice.
static SplitNode *find_leaf_holding_buffer(SplitNode *node, int buffer_id, int *tab_index) {
    if (!node) return NULL;
    if (node->dir == SPLIT_LEAF) {
        if (node->pane.buffer_id == buffer_id) {
            *tab_index = -1;
            return node;
        }
        for (size_t i = 0; i < node->pane.buffer_tabs.len; i++) {
            if (node->pane.buffer_tabs.items[i] == buffer_id) {
                *tab_index = (int)i;
                return node;
            }
        }
        return NULL;
    }
    for (size_t i = 0; i < node->children.len; i++) {
        SplitNode *found = find_leaf_holding_buffer(node->children.items[i], buffer_id, tab_index);
        if (found) return found;
    }
    return NULL;
}

bool ed_jump_to_buffer(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    const int ws_id = ed_buffer_at(e, (size_t)buffer_id)->workspace_id;
    // -1 = unscoped (dashboard/scratch): visible from any workspace, so
    // stay put. WorkspaceSwitch is a no-op when already there and also
    // hops projects when the workspace belongs to another loaded one.
    if (ws_id != -1 && ws_id != ed_active_workspace(e)->id && !ed_workspace_switch(e, ws_id)) return false;

    Workspace *ws = ed_mutable_active_workspace(e);
    for (size_t ti = 0; ti < ws->tabs.len; ti++) {
        int tab_index = -1;
        SplitNode *leaf = find_leaf_holding_buffer(ws->tabs.items[ti].root, buffer_id, &tab_index);
        if (!leaf) continue;
        ed_go_to_tab(e, (int)ti);
        ws->tabs.items[ti].active_pane_id = leaf->pane.id;
        if (tab_index >= 0) {
            leaf->pane.buffer_tab_index = tab_index;
            leaf->pane.buffer_id = buffer_id;
        }
        // Same mode bookkeeping as FocusPaneShowingBuffer: drop a live
        // terminal's forwarding mode if focus left one, then re-derive
        // the mode from the buffer landed on (Terminal again for a
        // terminal, Normal otherwise -- which also leaves Mode::Sidebar
        // when this was invoked from a sidebar's Enter).
        if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
        ed_clamp_cursor(e);
        ed_sync_mode_to_active_pane_buffer(e);
        return true;
    }
    // Nowhere in this workspace's layout (its pane was closed): show it
    // in the current pane instead so Enter still lands somewhere useful.
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_switch_to_buffer_for_lua(e, buffer_id);
    return true;
}

bool ed_reveal_buffer(EditorState *e, int buffer_id, bool to_top) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    int tab_index = -1;
    SplitNode *leaf = find_leaf_holding_buffer(ed_active_tab(e)->root, buffer_id, &tab_index);
    if (!leaf) return false;
    Pane *p = &leaf->pane;
    // tab_index < 0 means it's already the pane's visible buffer -- nothing
    // to bring forward, but `to_top` below still applies.
    if (tab_index >= 0) {
        p->buffer_tab_index = tab_index;
        p->buffer_id = buffer_id;
    }
    // ClampCursor only ever works on CurPane(), and this pane deliberately
    // isn't the focused one, so clamp its stored cursor here: whatever row
    // it was left on belongs to a previous (possibly longer) buffer or an
    // earlier revision of this one.
    const int max_row = imax(0, (int)ed_buffer_at(e, (size_t)buffer_id)->lines.len - 1);
    if (to_top) {
        p->cursor.row = 0;
        p->cursor.col = 0;
        p->scroll_row = 0;
    } else if (p->cursor.row > max_row) {
        p->cursor.row = max_row;
        p->cursor.col = 0;
    }
    if (p->scroll_row > max_row) p->scroll_row = max_row;
    return true;
}

int ed_cursor_row_for_buffer(EditorState *e, int buffer_id) {
    const Tab *tab = ed_active_tab_2(e);
    int pane_id = ed_find_pane_id_for_buffer(e, tab->root, buffer_id);
    if (pane_id < 0) return -1;
    const SplitNode *node = ed_find_node(e, tab->root, pane_id);
    return node ? node->pane.cursor.row : -1;
}

int ed_text_cols_for_buffer(EditorState *e, int buffer_id) {
    const Tab *tab = ed_active_tab_2(e);
    int pane_id = ed_find_pane_id_for_buffer(e, tab->root, buffer_id);
    if (pane_id < 0) return 0;
    const SplitNode *node = ed_find_node(e, tab->root, pane_id);
    return node ? node->pane.text_cols : 0;
}

void ed_set_pane_text_cols(EditorState *e, int pane_id, int cols) {
    SplitNode *node = (e->float_node_ && e->float_node_->pane.id == pane_id)
                          ? e->float_node_
                          : ed_find_node(e, ed_active_tab(e)->root, pane_id);
    if (node) node->pane.text_cols = imax(0, cols);
}

bool ed_is_buffer_on_screen(EditorState *e, int buffer_id) {
    return ed_find_pane_id_for_buffer(e, ed_active_tab_2(e)->root, buffer_id) >= 0;
}

bool ed_hide_buffer_in_active_tab(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    if (e->float_node_ && e->float_node_->pane.buffer_id == buffer_id) ed_close_float_pane(e, false);
    Tab *tab = ed_active_tab(e);
    bool hidden = false;
    // The same buffer can be the active tab of several split panes at
    // once; each iteration clears one of them.
    for (int guard = 0; guard < 256; guard++) {
        const int pane_id = ed_find_pane_id_for_buffer(e, tab->root, buffer_id);
        if (pane_id < 0) break;
        SplitNode *node = ed_find_node(e, tab->root, pane_id);
        if (!node) break;
        hidden = true;
        Pane *p = &node->pane;
        ed_ensure_buffer_tab_seeded(e, p);
        const size_t it = buffer_tabs_find(&p->buffer_tabs, buffer_id);
        const int removed_idx = it == p->buffer_tabs.len ? 0 : (int)it;
        if (it != p->buffer_tabs.len) array_remove(&p->buffer_tabs, it);
        if (p->buffer_tabs.len != 0) {
            // Land on the tab that sat right after it (clamped), the rule
            // PaneCloseBufferTab and BufferDeleteById both use.
            p->buffer_tab_index = imin(removed_idx, (int)p->buffer_tabs.len - 1);
            p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
            p->cursor = ed_clamp_position_in_buffer(e, p->buffer_id, p->cursor);
        } else if (tab->root->dir != SPLIT_LEAF) {
            // Nothing else to show here: drop the pane (same per-pane
            // state cleanup as ClosePane).
            editor_pdf_close_pane(e, pane_id);
            ed_remove_pane_node(e, &tab->root, pane_id);
            if (tab->active_pane_id == pane_id) {
                EdIntList ids = ARRAY_INIT;
                ed_collect_leaves(e, tab->root, &ids);
                if (ids.len != 0) tab->active_pane_id = ids.items[0];
                array_free(&ids);
            }
        } else {
            // The tab's only pane: a tab never has zero, so swap in some
            // other live buffer of this workspace (a fresh empty one if
            // there is none).
            int fallback = -1;
            for (int i = 0; i < (int)e->buffers_.len && fallback < 0; i++) {
                if (i == buffer_id || ed_buffer_at(e, (size_t)i)->deleted) continue;
                if (!ed_buffer_in_active_workspace(e, i)) continue;
                fallback = i;
            }
            if (fallback < 0) fallback = ed_create_empty_buffer(e);
            buffer_tabs_set_one(&p->buffer_tabs, fallback);
            p->buffer_tab_index = 0;
            p->buffer_id = fallback;
            p->cursor = (CursorPos){0, 0};
            p->scroll_row = 0;
        }
    }
    if (hidden) {
        ed_clamp_cursor(e);
        ed_sync_mode_to_active_pane_buffer(e);
    }
    return hidden;
}

void ed_focus_top_left_pane(EditorState *e) {
    Tab *tab = ed_active_tab(e);
    PaneRectList rects = ARRAY_INIT;
    ed_compute_rects(e, tab->root, 0.0f, 0.0f, 1.0f, 1.0f, &rects);
    if (rects.len == 0) {
        array_free(&rects);
        return;
    }
    const float kEps = 0.001f;
    const PaneRect *best = &rects.items[0];
    for (size_t i = 0; i < rects.len; i++) {
        const PaneRect *r = &rects.items[i];
        if (r->y0 < best->y0 - kEps || (fabsf(r->y0 - best->y0) <= kEps && r->x0 < best->x0 - kEps)) {
            best = r;
        }
    }
    tab->active_pane_id = best->pane_id;
    array_free(&rects);
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
}

bool ed_remove_pane_node(EditorState *e, SplitNode **node_ptr, int pane_id) {
    (void)e;
    return editor_split_remove_pane(node_ptr, pane_id);
}

int ed_create_empty_buffer(EditorState *e) {
    BufferCore *buffer = xmalloc(sizeof *buffer);
    editor_buffer_core_init(buffer);
    const int id = editor_buffer_table_append(e, buffer);
    // See Buffer::base_dir: the directory any relative name this buffer is
    // later given (`:e notes/x.org`, `:w out.txt`) is relative to.
    str_free(&buffer->base_dir);
    buffer->base_dir = edh_process_cwd();
    // Scoped to the active workspace (WORKSPACES_PLAN.md Phase 4); the
    // few deliberately unscoped buffers (startup buffer 0, :MepScratch)
    // reset this to -1 themselves.
    buffer->workspace_id = ed_active_workspace(e)->id;
    return id;
}

// --- Dashboard/scratch/zen (NVIM_PARITY_PLAN.md Part III Phase 12) -------

bool ed_should_show_dashboard(EditorState *e) {
    // Not WorkspaceCount() == 1 / buffers_.size() == 1: ProjectDetectGit
    // adopts existing git worktrees as extra workspaces (each with its own
    // fresh empty buffer) a moment after startup, which used to hide the
    // dashboard right after its first frame whenever the repo had any
    // worktree. Those adopted workspaces are just as untouched as the
    // bootstrap one, so "every workspace and every buffer is pristine"
    // is the real condition.
    if (ed_project_count(e) != 1 || !ed_project_is_pristine(e, ed_active_project(e))) return false;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_is_pristine(e, (int)i)) return false;
    }
    return true;
}

void ed_move_dashboard_selection(EditorState *e, int delta) {
    // Keep the virtual cursor on one of the two action rows.  This is
    // intentionally separate from CurPane().cursor: the backing startup
    // buffer remains empty until the user starts editing it.
    const int v = e->dashboard_selection_ + delta;
    e->dashboard_selection_ = v < 0 ? 0 : (v > 1 ? 1 : v);
}

void ed_activate_dashboard_selection(EditorState *e) {
    ed_run_command(e, e->dashboard_selection_ == 0 ? SV_LIT("MepProjects") : SV_LIT("MepHelp"));
}

bool ed_activate_dashboard_shortcut(EditorState *e, char shortcut) {
    // Keep these in the same order as DrawDashboard's action rows.  Besides
    // making the shortcut direct, updating the virtual cursor first leaves
    // the dashboard in the expected state if the command does not replace it
    // (for example, if a command is unavailable in a custom setup).
    switch (shortcut) {
        case 'p':
            e->dashboard_selection_ = 0;
            ed_run_command(e, SV_LIT("MepProjects"));
            return true;
        case 'h':
            e->dashboard_selection_ = 1;
            ed_run_command(e, SV_LIT("MepHelp"));
            return true;
        default:
            return false;
    }
}

bool ed_buffer_is_pristine(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return false;
    const BufferCore *buf = ed_buffer_at_2(e, (size_t)buffer_id);
    if (buf->modified || buf->filename.len != 0 || buf->scratch) return false;
    if (buf->lines.len != 1 || buf->lines.items[0].len != 0) return false;
    // A pathless buffer is not necessarily an *untouched* one: a terminal
    // (`:terminal`), a brand-new procedural image (mep.image_new) and a
    // brand-new 3D scene (mep.model_new) all keep their real content in a
    // side session and never write a line into Buffer::lines, so the text
    // checks above would call every one of them pristine. Every other
    // session kind is loaded from a file and so already fails on
    // filename. Without this an agent-created image/3D buffer would both
    // keep the dashboard up over it and, via BufferLabelForLua, stay out
    // of the buffer lists entirely.
    if (ed_is_terminal_buffer(e, buffer_id) || ed_get_image_editor(e, buffer_id) || ed_is_model3_d_buffer(e, buffer_id) ||
        ed_is_cad_sketch_buffer(e, buffer_id) || ed_is_cad_buffer(e, buffer_id) || ed_is_viewer_buffer(e, buffer_id) ||
        ed_is_music_buffer(e, buffer_id) || ed_is_youtube_buffer(e, buffer_id) || ed_is_exec_app_buffer(e, buffer_id)) {
        return false;
    }
    return true;
}

bool ed_workspace_is_pristine(EditorState *e, const Workspace *ws) {
    if (ws->tabs.len != 1) return false;
    const SplitNode *root = ws->tabs.items[0].root;
    if (!root || root->dir != SPLIT_LEAF) return false;
    return ed_buffer_is_pristine(e, root->pane.buffer_id);
}

bool ed_project_is_pristine(EditorState *e, const Project *project) {
    // Every workspace, not just a single one: git-worktree adoption
    // (ProjectDetectGit) adds untouched workspaces on its own.
    if (project->workspaces.len == 0) return false;
    for (size_t i = 0; i < project->workspaces.len; i++) {
        if (!ed_workspace_is_pristine(e, &project->workspaces.items[i])) return false;
    }
    return true;
}

void ed_open_scratch_buffer(EditorState *e) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (ed_buffer_at(e, i)->scratch) {
            ed_cur_pane(e)->buffer_id = (int)i;
            ed_clamp_cursor(e);
            return;
        }
    }
    int id = ed_create_empty_buffer(e);
    ed_buffer_at(e, (size_t)id)->scratch = true;
    ed_buffer_at(e, (size_t)id)->workspace_id = -1;  // one scratch buffer, visible from every workspace
    ed_cur_pane(e)->buffer_id = id;
    ed_clamp_cursor(e);
}

// FindOrCreateBuffer's `store` lambda: stores the freshly read `buf` over
// the revived deleted buffer when there is one, else as a new buffer, and
// returns the buffer's id. `buf` is left empty (moved from).
static int find_or_create_store(EditorState *e, BufferCore *buf, int reuse) {
    int id;
    if (reuse >= 0) {
        buf->workspace_id = ed_buffer_at(e, (size_t)reuse)->workspace_id;
        editor_buffer_core_move(ed_buffer_at(e, (size_t)reuse), buf);
        id = reuse;
    } else {
        BufferCore *stored = xmalloc(sizeof *stored);
        editor_buffer_core_init(stored);
        editor_buffer_core_move(stored, buf);
        stored->workspace_id = ed_active_workspace(e)->id;
        id = editor_buffer_table_append(e, stored);
    }
    // The session's saved folds for this path, if it has any. Every
    // route that opens a text file lands here, which is what makes a
    // file opened mid-session (the tree, :e, the picker, a split)
    // come back folded -- the startup-only restore could only ever
    // reach the files that were already open at startup, i.e. none at
    // all for the usual `mep` -> dashboard -> pick a file flow.
    ed_apply_saved_folds(e, ed_buffer_at(e, (size_t)id));
    return id;
}

int ed_find_or_create_buffer(EditorState *e, StrView path_in, bool *existed) {
    // Own copy: `path_in` may view a buffer's filename that `store` below
    // replaces, and fopen needs a NUL-terminated name.
    Str path_s = str_from(path_in);
    const StrView path = str_view(&path_s);
    // Keyed by (workspace, filename) -- decision 3: the same out-of-tree
    // file opened from two workspaces is two buffers; inside worktrees the
    // paths differ anyway.
    int reuse = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *bi = ed_buffer_at(e, i);
        if (bi->filename.len != 0 && sv_eq(str_view(&bi->filename), path)) {
            if (!bi->deleted) {
                if (existed) *existed = true;
                str_free(&path_s);
                return (int)i;
            }
            // Un-deletes it (BufferDelete's own comment) -- re-opening a
            // path whose buffer was `:bd`'d reuses that same buffer
            // object/index rather than silently staying hidden from
            // buffer_list/bnext/bprev while LoadFile happily starts
            // editing it again. Its contents are re-read from disk below,
            // like vim's :bd + :e, never resurrected from memory: the file
            // may have been deleted and recreated (the file tree's d then
            // a) or edited externally since, and showing the old text
            // back as if it were the file's is exactly the stale-buffer
            // bug this guards against.
            if (reuse < 0) reuse = (int)i;  // keep looking: a live match wins
        }
    }

    BufferCore buf;
    editor_buffer_core_init(&buf);
    str_set(&buf.filename, path);
    str_free(&buf.base_dir);
    buf.base_dir = edh_process_cwd();  // see Buffer::base_dir

#if defined(__EMSCRIPTEN__)
    char *result = mep_js_read_file(str_cstr(&path_s));
    Str res = str_from_cstr(result);
    free(result);
    if (sv_starts_with(str_view(&res), SV_LIT("OK\n"))) {
        if (existed) *existed = true;
        editor_buffer_lines_load_file_text(&buf.lines, sv_tail(str_view(&res), 3));
        ed_mepml_fill_includes(e, &buf, path);
    } else {
        // Not found (or no Deno bridge -- e.g. mep.html opened directly in
        // a plain browser tab): start a new empty buffer named `path`,
        // same as Vim treats a nonexistent path. Genuine write failures
        // still surface later, at :w.
        if (existed) *existed = false;
    }
    str_free(&res);
#else
    errno = 0;
    FILE *in = fopen(str_cstr(&path_s), "rb");
    if (!in) {
        const int open_error = errno;
        if (open_error != ENOENT) {
            str_clear(&e->status_message_);
            str_appendf(&e->status_message_, "E484: Can't open file \"%.*s\"", (int)path.len, path.ptr);
            if (open_error != 0) str_appendf(&e->status_message_, ": %s", strerror(open_error));
            editor_buffer_core_free(&buf);
            str_free(&path_s);
            return -1;
        }
        if (existed) *existed = false;
        const int id = find_or_create_store(e, &buf, reuse);
        editor_buffer_core_free(&buf);
        str_free(&path_s);
        return id;
    }
    if (existed) *existed = true;
    // Stamped BEFORE the read, not after, and from the same `path` spelling
    // the stream above resolved: if the file were rewritten *during* this
    // read, a stamp taken afterwards would match the new file while `lines`
    // held a mix, and the next save would overwrite it believing itself
    // current. Taken first, that race instead leaves a stamp that no longer
    // matches -- so the save asks rather than silently writing. Erring
    // toward one spurious prompt is the whole point of the guard.
    buf.disk = StatDiskStamp(path);
    Str content = STR_INIT;
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, in)) > 0) str_append_n(&content, chunk, got);
    fclose(in);
    editor_buffer_lines_load_file_text(&buf.lines, str_view(&content));
    str_free(&content);
#endif
    // A mepml document's include blocks take their files' lines (see
    // MepmlFillIncludes): the document on disk holds only the option.
    ed_mepml_fill_includes(e, &buf, path);

    const int id = find_or_create_store(e, &buf, reuse);
    editor_buffer_core_free(&buf);
    str_free(&path_s);
    return id;
}

void ed_split_current_pane(EditorState *e, SplitDir dir, StrView file_arg, bool new_pane_first) {
    if (e->float_node_) ed_close_float_pane(e, false);
    Tab *tab = ed_active_tab(e);
    SplitNode *active = ed_find_node(e, tab->root, tab->active_pane_id);
    if (!active) return;

    // A special-kind path (image/pdf/docx/odt/html/csv/xlsx/ods) needs
    // LoadFile's own detection -- FindOrCreateBuffer below only ever
    // creates a plain-text buffer, which for one of these paths means
    // garbled binary decoded as text instead of the real viewer/editor.
    // Route those through LoadFile instead, once the new pane is already
    // active (below): every special-kind branch there (OpenImageInPlace,
    // OpenPdfInPlace, ...) assigns into CurPane() itself, so calling it
    // there lands the file in the *new* pane, not the original one.
    const bool special = file_arg.len != 0 &&
                         (image_is_viewer_path(file_arg) || pdf_is_pdf_path(file_arg) || office_is_docx_path(file_arg) ||
                          office_is_odt_path(file_arg) || office_is_rtf_path(file_arg) || html_is_path(file_arg) ||
                          sheet_is_csv_path(file_arg) || sheet_is_xlsx_path(file_arg) || sheet_is_ods_path(file_arg));

    int new_buffer_id = active->pane.buffer_id;
    if (file_arg.len != 0 && !special) {
        int id = ed_find_or_create_buffer(e, file_arg, NULL);
        if (id < 0) return;
        new_buffer_id = id;
    }

    const int pane_id = e->next_pane_id_++;
    editor_split_leaf(active, dir, pane_id, new_buffer_id, file_arg.len == 0, false, new_pane_first);
    tab->active_pane_id = pane_id;
    if (special) ed_load_file(e, file_arg, false);
}

void ed_split_tab_bottom(EditorState *e, int buffer_id, float share) {
    ed_split_tab_edge(e, SPLIT_HORIZONTAL, buffer_id, share, false);
}

void ed_split_tab_left(EditorState *e, int buffer_id, float share) {
    ed_split_tab_edge(e, SPLIT_VERTICAL, buffer_id, share, true);
}

void ed_split_tab_right(EditorState *e, int buffer_id, float share) {
    ed_split_tab_edge(e, SPLIT_VERTICAL, buffer_id, share, false);
}

void ed_split_tab_edge(EditorState *e, SplitDir dir, int buffer_id, float share, bool new_pane_first) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return;
    if (ed_buffer_at(e, (size_t)buffer_id)->deleted) return;
    if (e->float_node_) ed_close_float_pane(e, false);
    Tab *tab = ed_active_tab(e);
    if (!tab->root) return;

    // std::clamp(share, kMinPaneShare, 1.0f - kMinPaneShare)
    const float hi = 1.0f - kMinPaneShare;
    share = share < kMinPaneShare ? kMinPaneShare : (hi < share ? hi : share);
    editor_tab_split_root(tab, dir, e->next_pane_id_++, buffer_id, share, new_pane_first);
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_call_lua_ref(EditorState *e, int ref) {
    if (ref != 0 && e->lua_) lua_env_call_ref(e->lua_, ref);
}

void ed_sync_mode_to_active_pane_buffer(EditorState *e) {
    if (ed_is_terminal_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Focus landing on a terminal pane always re-enters live keystroke
        // forwarding, never a stale Ctrl-\ Ctrl-N snapshot (EnterTerminal-
        // NormalMode) left over from a previous visit -- matches DrawPane's
        // (ui_pane_3.c) own comment that the live grid resumes "the instant
        // ... focus moves to a different pane [and back]". Without this,
        // switching focus here while mode_ was already Mode::Normal (e.g.
        // arriving from an ordinary buffer pane) left mode_ untouched, so
        // DrawPane's show_live_grid check -- which treats an active pane's
        // Mode::Normal as "snapshotted" -- rendered this pane's buffer
        // instead, which for a terminal holds no real text (blank) until
        // the 'i'/'a' special case in DispatchNormalKey jumped back to
        // Mode::Terminal.
        e->mode_ = EDITOR_MODE_TERMINAL;
    } else if (ed_is_image_editor_active(e, ed_cur_pane(e)->buffer_id)) {
        // Checked ahead of the plain IsImageBuffer branch below: an
        // image-editor-active buffer is also an image buffer (the editor
        // is opened over an existing ImageSession, see EnterImageEditor),
        // so this must win to resume the editor UI instead of dropping
        // back to the plain viewer on refocus.
        e->mode_ = EDITOR_MODE_IMAGE_EDITOR;
    } else if (ed_is_image_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_IMAGE;
    } else if (ed_is_model3_d_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_MODEL3_D;
    } else if (ed_is_cad_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_CAD;
    } else if (ed_is_cad_sketch_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_CAD_SKETCH;
    } else if (ed_is_pdf_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Preserve an active annotate sub-mode when focus re-lands on the
        // same PDF buffer -- a click-to-place-caret routes through
        // FocusPaneById (the pane click region), which always re-syncs even
        // when the pane didn't actually change. Without this guard every
        // annotate-mode click dropped straight back to the plain viewer.
        // Keyed on the focused session's own caret being initialised
        // (caret_page >= 0, set by EnterPdfAnnotateMode) so focusing a
        // *different* PDF pane still correctly falls to the plain viewer.
        PdfSession *ps = ed_get_pdf_mutable(e, ed_cur_pane(e)->id);
        if (e->mode_ == EDITOR_MODE_PDF_ANNOTATE && ps && ps->caret_page >= 0) {
            // keep Mode::PdfAnnotate
        } else {
            e->mode_ = EDITOR_MODE_PDF;
        }
    } else if (ed_is_video_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_VIDEO;
    } else if (ed_is_music_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_MUSIC;
    } else if (ed_is_exec_app_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_EXEC_APP;
    } else if (ed_is_youtube_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_YOUTUBE;
    } else if (ed_is_html_buffer(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_HTML;
    } else if (ed_is_sidebar_pane_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Always re-enters at row 0, same "no stale cross-buffer state"
        // reasoning as Office/Sheet's own re-enter-fresh comments below --
        // sidebar_pane_cursor_ is a single shared slot (SidebarInstance::
        // scroll_offset is the only genuinely per-instance state, see its
        // own comment), so switching which sidebar-pane buffer is focused
        // (a buffer-tab click/cycle, or focus landing here from elsewhere)
        // always starts its cursor back at the top rather than reusing
        // whatever row a *different* sidebar-pane buffer left behind.
        e->mode_ = EDITOR_MODE_SIDEBAR_PANE;
        e->sidebar_pane_cursor_ = 0;
    } else if (ed_is_office_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Always re-enters at OfficeNormal, never resumes mid-
        // OfficeInsert/Visual -- matches every other mode transition here.
        e->mode_ = EDITOR_MODE_OFFICE_NORMAL;
    } else if (ed_is_sheet_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Re-enters at SheetNormal, same reasoning as Office above -- unless
        // a cell is open for editing. The editor is drawn in the cell, so a
        // click into it (which focuses the pane through its catch-all click
        // region) must keep the typing going, as a deck's text box does,
        // rather than strand an open cell that keys no longer reach.
        const SheetSession *ss = ed_get_sheet(e, ed_cur_pane(e)->buffer_id);
        e->mode_ = ss && ss->editing ? EDITOR_MODE_SHEET_INSERT : EDITOR_MODE_SHEET_NORMAL;
    } else if (ed_is_pres_buffer(e, ed_cur_pane(e)->buffer_id)) {
        // Keeps typing: a click into the text being typed focuses its own
        // pane (the pane's catch-all click region) mid-edit -- and keeps a
        // command line a click just opened (double-clicking an equation
        // puts its TeX there).
        if (e->mode_ != EDITOR_MODE_PRES_INSERT && e->mode_ != EDITOR_MODE_COMMAND) e->mode_ = EDITOR_MODE_PRES_NORMAL;
    } else if (ed_is_kanban_view_active(e, ed_cur_pane(e)->buffer_id)) {
        // Unlike every branch above, this isn't a buffer *identity* check
        // (a Kanban/Gantt view sits over an ordinary org text buffer) --
        // see org_view_mode_'s own comment. Always re-enters at
        // KanbanNormal, never resumes mid-KanbanInsert, same reasoning as
        // Office/Sheet above.
        e->mode_ = EDITOR_MODE_KANBAN_NORMAL;
    } else if (ed_is_gantt_view_active(e, ed_cur_pane(e)->buffer_id)) {
        e->mode_ = EDITOR_MODE_GANTT_NORMAL;
    } else if (e->mode_ == EDITOR_MODE_TERMINAL || e->mode_ == EDITOR_MODE_IMAGE || e->mode_ == EDITOR_MODE_IMAGE_EDITOR ||
               e->mode_ == EDITOR_MODE_MODEL3_D || e->mode_ == EDITOR_MODE_PDF || e->mode_ == EDITOR_MODE_PDF_NAV ||
               e->mode_ == EDITOR_MODE_PDF_ANNOTATE || e->mode_ == EDITOR_MODE_VIDEO || e->mode_ == EDITOR_MODE_MUSIC ||
               e->mode_ == EDITOR_MODE_EXEC_APP || e->mode_ == EDITOR_MODE_YOUTUBE || e->mode_ == EDITOR_MODE_HTML ||
               e->mode_ == EDITOR_MODE_OFFICE_NORMAL || e->mode_ == EDITOR_MODE_OFFICE_INSERT ||
               e->mode_ == EDITOR_MODE_OFFICE_VISUAL || e->mode_ == EDITOR_MODE_SHEET_NORMAL ||
               e->mode_ == EDITOR_MODE_SHEET_INSERT || e->mode_ == EDITOR_MODE_SHEET_VISUAL ||
               e->mode_ == EDITOR_MODE_PRES_NORMAL || e->mode_ == EDITOR_MODE_PRES_INSERT ||
               e->mode_ == EDITOR_MODE_KANBAN_NORMAL || e->mode_ == EDITOR_MODE_KANBAN_INSERT ||
               e->mode_ == EDITOR_MODE_GANTT_NORMAL || e->mode_ == EDITOR_MODE_GANTT_INSERT ||
               e->mode_ == EDITOR_MODE_SIDEBAR || e->mode_ == EDITOR_MODE_SIDEBAR_PANE) {
        // Mode::Sidebar included here (unlike every other case above,
        // it's not a *buffer-type*-driven mode, it's an input-focus one)
        // -- opening a plain-text file from a sidebar (e.g. the built-in
        // file tree's Enter-on-a-file, kBuiltinFileTree's on_click ->
        // mep.open -> LoadFile -> here) landed on an ordinary buffer that
        // doesn't match any branch above, so mode_ was silently left at
        // Mode::Sidebar even though the real pane it just switched to is
        // now showing plain text. Every keypress still routed to
        // HandleSidebarInput() (the editor's mode_ dispatch switches purely
        // on mode_, independent of which pane/buffer is "active"), so
        // typing did nothing and even hjkl was reinterpreted as sidebar
        // navigation -- reported as "stuck in sidebar mode after opening
        // a file, only a mouse click in the pane recovers it." A newly
        // stale focused_sidebar_id_ is fine left as-is here, same as the
        // mod1+hjkl pane-blur case (DrawSidebars' own comment)
        // -- every reader of it already gates on mode_ == Mode::Sidebar
        // first, not on focused_sidebar_id_ alone.
        e->mode_ = EDITOR_MODE_NORMAL;
    }
}

bool ed_is_video_buffer(EditorState *e, int buffer_id) { return editor_video_find(e, buffer_id) != NULL; }

VideoSession *ed_get_video_mutable(EditorState *e, int buffer_id) { return editor_video_find(e, buffer_id); }

Str ed_special_buffer_name(EditorState *e, int buffer_id) {
    if (ed_is_youtube_buffer(e, buffer_id)) return str_from(SV_LIT("YT"));
    if (ed_is_mail_buffer(e, buffer_id)) return ed_mail_display_title(e, buffer_id, true);
    // An :exec pane goes by its command.
    const ExecAppSession *session = ed_find_exec_app_session(e, buffer_id);
    if (session) return str_from(str_view(&session->label));
    return (Str)STR_INIT;
}

void ed_open_video_in_place(EditorState *e, StrView path) {
    int buffer_id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *bi = ed_buffer_at(e, i);
        if (!bi->deleted && bi->filename.len != 0 && sv_eq(str_view(&bi->filename), path)) {
            buffer_id = (int)i;
            break;
        }
    }
    if (buffer_id < 0) {
        MovInfo mov = {0};
        Str error = STR_INIT;
        Str path_c = str_from(path);
        const bool ok = mov_open_file(str_cstr(&path_c), &mov, &error);
        str_free(&path_c);
        if (!ok) {
            str_clear(&e->status_message_);
            str_appendf(&e->status_message_, "E-\"%.*s\": %s", (int)path.len, path.ptr, str_cstr(&error));
            str_free(&error);
            return;
        }
        str_free(&error);
        buffer_id = ed_create_empty_buffer(e);
        str_set(&ed_buffer_at(e, (size_t)buffer_id)->filename, path);
        editor_video_store(e, buffer_id, path, &mov);
    }
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    str_clear(&e->status_message_);
}

void ed_ensure_video_frames_decoded(EditorState *e, int buffer_id) {
    editor_video_update(ed_get_video_mutable(e, buffer_id), gfx_get_time());
}

void ed_handle_video_input(EditorState *e) {
    VideoSession *session = ed_get_video_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!session) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    switch (editor_video_input(session, (int)e->leader_key_, e->whichkey_bindings_.len != 0)) {
        case VIDEO_INPUT_COMMAND: ed_enter_command(e); break;
        case VIDEO_INPUT_LEADER: ed_trigger_which_key(e); break;
        case VIDEO_INPUT_NONE: break;
    }
}

// --- Spreadsheet panes --------------------------------------------------

bool ed_wants_full_frame_rate(EditorState *e) {
    if (editor_video_is_playing(e)) return true;
    for (size_t i = 0; i < editor_youtube_count(e); ++i) {
        const YoutubeSession *session = editor_youtube_at(e, i);
        if (session->playback.playing && !session->playback.paused) return true;
    }
    return editor_cad_viewer_any_playing(e);
}

void ed_close_pane(EditorState *e) {
    // :close (and the header's x) on the floating pane closes the float,
    // never the docked pane underneath it.
    if (e->float_node_) {
        ed_close_float_pane(e, false);
        return;
    }
    Tab *tab = ed_active_tab(e);
    if (tab->root->dir == SPLIT_LEAF) {
        // Only one pane in this tab: closing it closes the tab.
        if (ed_tabs(e)->len > 1) {
            ed_tab_delete(e);
        } else {
            str_set(&e->status_message_, SV_LIT("E444: Cannot close last window"));
        }
        return;
    }

    // Drop this pane's PDF view state (if any) -- keyed by pane id, so it
    // would otherwise linger after the pane is gone. The shared per-buffer
    // PdfBufferState (document + annotations) stays: other panes may still
    // view the file, and it's switchable back into this slot later. Erasing
    // the PdfSession destroys its render_job future, which (std::async)
    // joins any in-flight render before the aliased doc can be touched.
    editor_pdf_close_pane(e, tab->active_pane_id);

    ed_remove_pane_node(e, &tab->root, tab->active_pane_id);

    EdIntList ids = ARRAY_INIT;
    ed_collect_leaves(e, tab->root, &ids);
    if (ids.len != 0) tab->active_pane_id = ids.items[0];
    array_free(&ids);
    // A terminal's buffer/PTY session outlives the pane that showed it,
    // same as any other buffer type -- switchable back into view later via
    // mep.buffers() (l_buffer_switch), not killed just because its one
    // pane closed.
    ed_sync_mode_to_active_pane_buffer(e);
}

// --- Floating editable pane (see the old C++ editor.h) ---------------------------------

bool ed_open_float_pane(EditorState *e, StrView path, int row, bool save_on_close, int on_close_ref, bool escape_dismiss) {
    if (path.len == 0) {
        str_set(&e->status_message_, SV_LIT("E32: No file name"));
        if (on_close_ref != 0 && e->lua_) lua_env_unref(e->lua_, on_close_ref);
        return false;
    }
    if (e->float_node_) ed_close_float_pane(e, false);
    int buffer_id = ed_find_or_create_buffer(e, path, NULL);
    if (buffer_id < 0) {
        str_clear(&e->status_message_);
        str_appendf(&e->status_message_, "E484: Can't open file \"%.*s\"", (int)path.len, path.ptr);
        if (on_close_ref != 0 && e->lua_) lua_env_unref(e->lua_, on_close_ref);
        return false;
    }
    // Opened from a focused sidebar (the Todo panel's 'e'): leave sidebar
    // mode the way Escape would, remembering which row to come back to.
    e->float_return_sidebar_id_ = 0;
    if (e->mode_ == EDITOR_MODE_SIDEBAR) {
        e->float_return_sidebar_id_ = e->focused_sidebar_id_;
        e->float_return_sidebar_row_ = e->sidebar_cursor_;
        e->focused_sidebar_id_ = 0;
        ed_restore_from_overlay(e);
    }
    SplitNode *node = split_node_new();
    node->dir = SPLIT_LEAF;
    node->pane.id = e->next_pane_id_++;
    node->pane.buffer_id = buffer_id;
    buffer_tabs_set_one(&node->pane.buffer_tabs, buffer_id);
    node->pane.cursor = ed_clamp_position_in_buffer(e, buffer_id, (CursorPos){imax(0, row), 0});
    // float_node_ = std::move(node): drops any float the hook above opened.
    split_node_delete(e->float_node_);
    e->float_node_ = node;
    e->float_workspace_id_ = ed_active_workspace(e)->id;
    e->float_tab_index_ = ed_active_workspace(e)->active_tab;
    e->float_save_on_close_ = save_on_close;
    e->float_on_close_ref_ = on_close_ref;
    e->float_escape_dismiss_ = escape_dismiss;
    ed_cancel_pending_normal_state(e);
    e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
    ed_clamp_cursor(e);
    return true;
}

void ed_close_float_pane(EditorState *e, bool force_write) {
    if (!e->float_node_) return;
    const int buffer_id = e->float_node_->pane.buffer_id;
    bool wrote = false;
    if ((e->float_save_on_close_ || force_write) && buffer_id >= 0 && buffer_id < (int)e->buffers_.len) {
        // Buf() is still the float's buffer here (float_node_ is set), so
        // SaveFile writes exactly what was edited.
        const BufferCore *b = ed_buffer_at(e, (size_t)buffer_id);
        // `force_write` is ZZ, the explicit confirm, which this function's
        // own contract already defines as writing unconditionally -- so it
        // also overrides SaveBuffer's changed-on-disk guard. It has to:
        // the commit-message float writes the repo's own COMMIT_EDITMSG,
        // which git itself rewrites on every commit, and a confirmed commit
        // message must not be refusable because of that.
        if ((b->modified || force_write) && !b->deleted && b->filename.len != 0) {
            // A copy: saving may touch the buffer's own filename.
            Str filename = str_from(str_view(&b->filename));
            wrote = ed_save_file(e, str_view(&filename), force_write);
            str_free(&filename);
        }
    }
    split_node_delete(e->float_node_);
    e->float_node_ = NULL;
    e->float_escape_dismiss_ = true;
    const int sidebar_id = e->float_return_sidebar_id_;
    const int sidebar_row = e->float_return_sidebar_row_;
    e->float_return_sidebar_id_ = 0;
    ed_cancel_pending_normal_state(e);
    e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
    ed_clamp_cursor(e);
    // Back to the sidebar row this was opened from, if that sidebar is
    // still open (FocusSidebarRow clamps the row -- the list may have
    // changed under the edit).
    if (sidebar_id != 0 && ed_is_sidebar_open(e, sidebar_id)) ed_focus_sidebar_row(e, sidebar_id, sidebar_row);
    // Last, once the float is fully gone: the callback (the git panel's
    // commit-on-close) may itself open prompts or another float.
    const int on_close_ref = e->float_on_close_ref_;
    e->float_on_close_ref_ = 0;
    if (on_close_ref != 0 && e->lua_) {
        lua_env_call_ref_with_bool(e->lua_, on_close_ref, wrote);
        lua_env_unref(e->lua_, on_close_ref);
    }
}

void ed_validate_float_pane(EditorState *e) {
    if (!e->float_node_) return;
    const int buffer_id = e->float_node_->pane.buffer_id;
    const bool buffer_gone =
        buffer_id < 0 || buffer_id >= (int)e->buffers_.len || ed_buffer_at(e, (size_t)buffer_id)->deleted;
    if (buffer_gone || ed_active_workspace(e)->id != e->float_workspace_id_ ||
        ed_active_workspace(e)->active_tab != e->float_tab_index_) {
        // The buffer may already be gone (or belong to another workspace's
        // panes): never write it from here.
        e->float_save_on_close_ = false;
        e->float_return_sidebar_id_ = 0;
        ed_close_float_pane(e, false);
    }
}

void ed_cycle_pane(EditorState *e, int delta) {
    if (e->float_node_) ed_close_float_pane(e, false);
    Tab *tab = ed_active_tab(e);
    EdIntList ids = ARRAY_INIT;
    ed_collect_leaves(e, tab->root, &ids);
    size_t it = 0;
    while (it < ids.len && ids.items[it] != tab->active_pane_id) it++;
    if (ids.len <= 1 || it == ids.len) {
        array_free(&ids);
        return;
    }
    int idx = (int)it;
    int n = (int)ids.len;
    idx = ((idx + delta) % n + n) % n;
    tab->active_pane_id = ids.items[(size_t)idx];
    array_free(&ids);
}

// --- Window tiling-manager layer (NVIM_PARITY_PLAN.md Part III Phase 14) --

void ed_ensure_buffer_tab_seeded(EditorState *e, Pane *p) {
    (void)e;
    bool has_current = buffer_tabs_find(&p->buffer_tabs, p->buffer_id) != p->buffer_tabs.len;
    if (!has_current) {
        buffer_tabs_set_one(&p->buffer_tabs, p->buffer_id);
        p->buffer_tab_index = 0;
    }
}

void ed_pane_open_buffer_in_tab(EditorState *e, StrView path) {
    int buffer_id = ed_find_or_create_buffer(e, path, NULL);
    if (buffer_id < 0) return;
    ed_pane_open_buffer_id_in_tab(e, buffer_id);
}

void ed_pane_open_buffer_id_in_tab(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return;
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    // Already one of this pane's tabs: switch to it rather than add a
    // duplicate tab for the same buffer.
    const size_t existing = buffer_tabs_find(&p->buffer_tabs, buffer_id);
    if (existing != p->buffer_tabs.len) {
        p->buffer_tab_index = (int)existing;
    } else {
        array_insert(&p->buffer_tabs, (size_t)(p->buffer_tab_index + 1), buffer_id);
        p->buffer_tab_index++;
    }
    p->buffer_id = buffer_id;
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_pane_next_buffer_tab(EditorState *e) {
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    if (p->buffer_tabs.len <= 1) return;
    p->buffer_tab_index = (p->buffer_tab_index + 1) % (int)p->buffer_tabs.len;
    p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_pane_prev_buffer_tab(EditorState *e) {
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    if (p->buffer_tabs.len <= 1) return;
    int n = (int)p->buffer_tabs.len;
    p->buffer_tab_index = (p->buffer_tab_index - 1 + n) % n;
    p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

// mod1+Ctrl+Tab / mod1+Ctrl+Shift+Tab: the "move" counterpart of
// PaneNextBufferTab/PanePrevBufferTab's "navigate" -- the same buffer
// stays active (you keep editing it, cursor and all), it just changes
// place in the pane's own tab strip. Wraps at both ends, like the
// stepping pair it mirrors.
void ed_move_pane_buffer_tab(EditorState *e, int delta) {
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    const int n = (int)p->buffer_tabs.len;
    if (n <= 1 || delta == 0) return;
    const int from = p->buffer_tab_index;
    const int to = ((from + delta) % n + n) % n;
    if (to == from) return;
    const int moved = p->buffer_tabs.items[(size_t)from];
    array_remove(&p->buffer_tabs, (size_t)from);
    // Erase-then-insert so a wrap lands where it reads: stepping forward
    // off the last tab makes it the first, and back off the first makes it
    // the last (`to` indexes the already-shortened vector in both cases).
    array_insert(&p->buffer_tabs, (size_t)to, moved);
    p->buffer_tab_index = to;
    p->buffer_id = moved;
}

void ed_go_to_pane_buffer_tab(EditorState *e, int index) {
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    if (p->buffer_tabs.len == 0) return;
    p->buffer_tab_index = imax(0, imin(index, (int)p->buffer_tabs.len - 1));
    p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_pane_close_buffer_tab(EditorState *e) {
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    if (p->buffer_tabs.len <= 1) {
        ed_close_pane(e);
        return;
    }
    array_remove(&p->buffer_tabs, (size_t)p->buffer_tab_index);
    if (p->buffer_tab_index >= (int)p->buffer_tabs.len) {
        p->buffer_tab_index = (int)p->buffer_tabs.len - 1;
    }
    p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_pane_close_buffer_tab_and_delete(EditorState *e) {
    // The float's header x: close the float, keep the buffer (it may
    // still be open in a docked pane, and the Todo panel reads it).
    if (e->float_node_) {
        ed_close_float_pane(e, false);
        return;
    }
    Pane *p = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, p);
    const int target = p->buffer_id;
    if (target < 0 || target >= (int)e->buffers_.len) return;
    if (ed_buffer_at(e, (size_t)target)->modified) {
        str_set(&e->status_message_, SV_LIT("E37: No write since last change (:w to save, :bd! to discard)"));
        return;
    }
    // Tab first, then buffer: PaneCloseBufferTab handles this pane's own
    // bookkeeping (next tab becomes active / pane closes / E444 on the
    // last window), and BufferDeleteById then sweeps `target` out of
    // every remaining pane -- including this one in the last-window case,
    // where it swaps in a fallback buffer instead.
    ed_pane_close_buffer_tab(e);
    ed_buffer_delete_by_id(e, target, /*force=*/false);
}

void ed_buffer_delete(EditorState *e, bool force) { ed_buffer_delete_by_id(e, ed_cur_pane(e)->buffer_id, force); }

// BufferDeleteById's pick_fallback lambda.
typedef struct BufferDeleteFallback {
    EditorState *e;
    int target;
    int fallback_id;
} BufferDeleteFallback;

// Finds (and caches) a buffer id to fall back to when a pane's last
// remaining buffer tab is the one being deleted: an existing non-deleted
// buffer other than `target`, or a freshly created empty buffer if none
// exist.
static int buffer_delete_pick_fallback(BufferDeleteFallback *ctx) {
    if (ctx->fallback_id >= 0) return ctx->fallback_id;
    for (int i = 0; i < (int)ctx->e->buffers_.len; i++) {
        if (i != ctx->target && !ed_buffer_at(ctx->e, (size_t)i)->deleted) {
            ctx->fallback_id = i;
            return ctx->fallback_id;
        }
    }
    ctx->fallback_id = ed_create_empty_buffer(ctx->e);  // every buffer was deleted -- never leave a pane with none
    return ctx->fallback_id;
}

void ed_buffer_delete_by_id(EditorState *e, int target, bool force) {
    if (target < 0 || target >= (int)e->buffers_.len) return;
    BufferCore *buf = ed_buffer_at(e, (size_t)target);
    if (buf->deleted) return;  // already gone (e.g. a stray repeated :bd)
    // :bd on a float that never writes its buffer (save_on_close=false --
    // the git commit message float, where it is the typed-out abort next
    // to mod1+d) leaves the file on disk untouched either way, so the
    // unsaved-changes guard below has nothing to protect and would only
    // stand between the user and dismissing the float.
    if (e->float_node_ && e->float_node_->pane.buffer_id == target && !e->float_save_on_close_) force = true;
    if (!force && buf->modified) {
        str_set(&e->status_message_, SV_LIT("E37: No write since last change (add ! to override)"));
        return;
    }
    if (e->float_node_ && e->float_node_->pane.buffer_id == target) {
        // CloseFloatPane runs the float's on_close hook, which is Lua (the
        // git panel's commit-or-cancel) and may itself create or delete
        // buffers -- so `buf` above can dangle across this call, and this
        // very buffer may already be gone by the time it returns (the
        // commit flow's own mep.buffer_delete). Bail out in that case and
        // re-resolve the reference otherwise.
        ed_close_float_pane(e, false);
        if (target >= (int)e->buffers_.len || ed_buffer_at(e, (size_t)target)->deleted) return;
    }
    ed_buffer_at(e, (size_t)target)->deleted = true;
    editor_imgedit_remove(e, target);
    ed_notebook_close_session(e, target);
    // A terminal buffer: stop its program and drop the session. Left
    // alone, the child kept running with no pane able to show it, and it
    // still counted as a terminal -- so a mod1+Enter source that had sent
    // to it kept sending there (a closed-and-reopened language UI console).
    const EditorTerminalSession *term = ed_get_terminal(e, target);
    if (term) {
#if !defined(__EMSCRIPTEN__)
        if (term->job_id > 0) job_manager_kill(term->job_id);
#endif
        editor_term_remove(e, target);
    }
    editor_music_remove(e, target);
    // An :exec pane: its program is asked to close (it may ask about
    // unsaved work first), and stopped if it has not within a few seconds.
    ed_exec_app_close(e, target);
    // A mail pane: its IMAP jobs are cancelled and its state dropped.
    ed_mail_teardown(e, target);
    editor_html_session_remove(e, target);
    // Likewise a YouTube pane: kill its decoder/search jobs and close its
    // audio stream so :bd actually stops the video.
    YoutubeSession *yt = editor_youtube_remove(e, target);
    if (yt) {
        ed_youtube_close_session(e, yt);
        editor_youtube_session_free(yt);
    }

    // Computed lazily -- only if some pane actually ends up with nothing
    // left in its own buffer_tabs once `target` is removed from it.
    BufferDeleteFallback fallback = {e, target, -1};

    LayoutTabs *tabs = ed_tabs(e);
    for (size_t ti = 0; ti < tabs->len; ti++) {
        Tab *tab = &tabs->items[ti];
        EdIntList pane_ids = ARRAY_INIT;
        ed_collect_leaves(e, tab->root, &pane_ids);
        for (size_t k = 0; k < pane_ids.len; k++) {
            const int pane_id = pane_ids.items[k];
            SplitNode *node = ed_find_node(e, tab->root, pane_id);
            if (!node) continue;
            Pane *p = &node->pane;
            ed_ensure_buffer_tab_seeded(e, p);
            const size_t it = buffer_tabs_find(&p->buffer_tabs, target);
            if (it == p->buffer_tabs.len) continue;  // this pane never had `target` open at all
            const bool was_active = (p->buffer_id == target);
            const int removed_idx = (int)it;
            array_remove(&p->buffer_tabs, it);
            if (p->buffer_tabs.len == 0) {
                const int fb = buffer_delete_pick_fallback(&fallback);
                buffer_tabs_set_one(&p->buffer_tabs, fb);
            }
            if (was_active) {
                // Land on whatever now occupies the removed tab's own
                // position (the tab that used to sit right after it),
                // clamped down if it was the last one -- same "which tab
                // becomes active" rule PaneCloseBufferTab already uses.
                p->buffer_tab_index = imin(removed_idx, (int)p->buffer_tabs.len - 1);
                p->buffer_id = p->buffer_tabs.items[(size_t)p->buffer_tab_index];
                // p's own cursor may not even be in-bounds for whatever
                // buffer it just landed on (a different buffer entirely,
                // in the fallback case) -- ClampPositionInBuffer, not
                // ClampCursor, since this may not be CurPane() (the same
                // deleted buffer can be the active tab in more than one
                // split pane at once).
                p->cursor = ed_clamp_position_in_buffer(e, p->buffer_id, p->cursor);
            } else {
                // `target` was only a background tab here -- stay on
                // whatever was already active, just re-locate its
                // (possibly shifted-down-by-one) index in the array.
                const size_t ait = buffer_tabs_find(&p->buffer_tabs, p->buffer_id);
                p->buffer_tab_index = (ait != p->buffer_tabs.len) ? (int)ait : 0;
            }
        }
        array_free(&pane_ids);
    }
    ed_clamp_cursor(e);
    ed_sync_mode_to_active_pane_buffer(e);
    str_clear(&e->status_message_);
    str_appendf(&e->status_message_, "Buffer %d deleted", target);
}

void ed_swap_pane_direction(EditorState *e, StrView direction) {
    // A focused sidebar is not a node in the split tree, so there is
    // nothing to swap it with here; reordering a dock's stack is
    // mod1+Ctrl+j/k's job (PaneMoveBufferTabToNeighbor's own Mode::Sidebar
    // branch), not this one's.
    if (e->mode_ == EDITOR_MODE_SIDEBAR) return;
    Tab *tab = ed_active_tab(e);
    const int neighbor_id = ed_find_neighbor_pane_id(e, tab->active_pane_id, direction);
    if (neighbor_id < 0 || neighbor_id == tab->active_pane_id) return;
    SplitNode *here = ed_find_node(e, tab->root, tab->active_pane_id);
    SplitNode *there = ed_find_node(e, tab->root, neighbor_id);
    if (!here || !there || here == there) return;
    // The whole Pane moves, pane id included: the layout tree keeps its
    // shape and every split's sizes, the two panes just exchange slots.
    // That is also what carries focus along -- tab.active_pane_id still
    // names the pane the user was in, which now sits where the neighbor
    // was, so the cursor travels with the content rather than staying put
    // in the position it left behind. Pressing the same chord again
    // therefore keeps walking the same pane further that way.
    const Pane tmp = here->pane;
    here->pane = there->pane;
    there->pane = tmp;
}

void ed_pane_move_buffer_tab_to_neighbor(EditorState *e, StrView direction) {
    // A focused sidebar isn't a node in the split tree and has no buffer
    // tabs to move; the "move it that way" gesture becomes reordering the
    // dock's vertical stack instead (see the header comment).
    if (e->mode_ == EDITOR_MODE_SIDEBAR) {
        ed_swap_sidebar_in_stack(e, e->focused_sidebar_id_, direction);
        return;
    }
    Tab *tab = ed_active_tab(e);
    int neighbor_id = ed_find_neighbor_pane_id(e, tab->active_pane_id, direction);
    if (neighbor_id < 0) return;
    SplitNode *neighbor_node = ed_find_node(e, tab->root, neighbor_id);
    if (!neighbor_node) return;

    Pane *src = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, src);
    int moved_buffer_id = src->buffer_id;
    bool was_last_tab = src->buffer_tabs.len <= 1;
    array_remove(&src->buffer_tabs, (size_t)src->buffer_tab_index);
    if (src->buffer_tabs.len != 0) {
        if (src->buffer_tab_index >= (int)src->buffer_tabs.len) {
            src->buffer_tab_index = (int)src->buffer_tabs.len - 1;
        }
        src->buffer_id = src->buffer_tabs.items[(size_t)src->buffer_tab_index];
        ed_clamp_cursor(e);
    }

    Pane *dst = &neighbor_node->pane;
    ed_ensure_buffer_tab_seeded(e, dst);
    array_insert(&dst->buffer_tabs, (size_t)(dst->buffer_tab_index + 1), moved_buffer_id);
    dst->buffer_tab_index++;
    dst->buffer_id = moved_buffer_id;

    if (was_last_tab) ed_close_pane(e);
    // Follow the moved buffer into its new pane -- left alone, focus would
    // either strand behind in `src` (still a live pane when it keeps other
    // tabs, just minus this one) or, worse, get reset by ClosePane's own
    // "whichever leaf CollectLeaves lists first" fallback (usually the
    // file tree) when `src` closed. Neither lets mod1+Ctrl+hjkl be pressed
    // repeatedly to keep walking the same buffer further in one direction,
    // which is the whole point of the gesture. `neighbor_id` (not
    // neighbor_node, possibly dangling if closing `src` collapsed a
    // now-single-child ancestor split around it) is still valid: ids are
    // stable across that move, only tree position/pointers shift.
    tab->active_pane_id = neighbor_id;
    if (e->mode_ == EDITOR_MODE_TERMINAL) e->mode_ = EDITOR_MODE_NORMAL;
    ed_sync_mode_to_active_pane_buffer(e);
}

// A non-owning view of panes[from, to) (the C++ built a std::vector copy
// of the range; only ever read, so a view behaves the same).
static EdPaneList pane_list_view(const EdPaneList *panes, size_t from, size_t to) {
    EdPaneList view = ARRAY_INIT;
    view.items = panes->items + from;
    view.len = to - from;
    view.cap = view.len;
    return view;
}

SplitNode *ed_build_spiral_layout(EditorState *e, const EdPaneList *panes, bool horizontal_next) {
    SplitNode *node = split_node_new();
    if (panes->len == 1) {
        node->dir = SPLIT_LEAF;
        editor_pane_copy(&node->pane, &panes->items[0]);
        return node;
    }
    node->dir = horizontal_next ? SPLIT_HORIZONTAL : SPLIT_VERTICAL;
    SplitNode *first = split_node_new();
    first->dir = SPLIT_LEAF;
    editor_pane_copy(&first->pane, &panes->items[0]);
    const EdPaneList rest = pane_list_view(panes, 1, panes->len);
    array_push(&node->children, first);
    array_push(&node->children, ed_build_spiral_layout(e, &rest, !horizontal_next));
    return node;
}

// ApplyLayout's make_leaf lambda: wraps a pane in a fresh leaf SplitNode.
static SplitNode *layout_make_leaf(const Pane *p) {
    SplitNode *n = split_node_new();
    n->dir = SPLIT_LEAF;
    editor_pane_copy(&n->pane, p);
    return n;
}

// ApplyLayout's make_stack lambda: a SplitNode containing one leaf child
// per pane, stacked along `dir`.
static SplitNode *layout_make_stack(SplitDir dir, const EdPaneList *items) {
    SplitNode *n = split_node_new();
    n->dir = dir;
    for (size_t i = 0; i < items->len; i++) array_push(&n->children, layout_make_leaf(&items->items[i]));
    return n;
}

void ed_apply_layout(EditorState *e, StrView kind) {
    Tab *tab = ed_active_tab(e);
    EdIntList ids = ARRAY_INIT;
    ed_collect_leaves(e, tab->root, &ids);
    if (ids.len <= 1) {
        array_free(&ids);
        return;
    }

    EdPaneList panes = ARRAY_INIT;
    array_reserve(&panes, ids.len);
    for (size_t i = 0; i < ids.len; i++) {
        SplitNode *n = ed_find_node(e, tab->root, ids.items[i]);
        if (n) {
            Pane copy;
            editor_pane_init(&copy);
            editor_pane_copy(&copy, &n->pane);
            array_push(&panes, copy);
        }
    }
    array_free(&ids);

    SplitNode *new_root = NULL;
    if (sv_eq_cstr(kind, "master-left") || sv_eq_cstr(kind, "master-right") || sv_eq_cstr(kind, "master-top") ||
        sv_eq_cstr(kind, "master-bottom")) {
        const Pane *master = &panes.items[0];
        const EdPaneList rest = pane_list_view(&panes, 1, panes.len);
        bool side = (sv_eq_cstr(kind, "master-left") || sv_eq_cstr(kind, "master-right"));
        bool master_first = (sv_eq_cstr(kind, "master-left") || sv_eq_cstr(kind, "master-top"));
        new_root = split_node_new();
        new_root->dir = side ? SPLIT_VERTICAL : SPLIT_HORIZONTAL;
        SplitNode *master_leaf = layout_make_leaf(master);
        SplitNode *stack = layout_make_stack(side ? SPLIT_HORIZONTAL : SPLIT_VERTICAL, &rest);
        if (master_first) {
            array_push(&new_root->children, master_leaf);
            array_push(&new_root->children, stack);
        } else {
            array_push(&new_root->children, stack);
            array_push(&new_root->children, master_leaf);
        }
    } else if (sv_eq_cstr(kind, "grid-h")) {
        new_root = layout_make_stack(SPLIT_HORIZONTAL, &panes);
    } else if (sv_eq_cstr(kind, "grid-v")) {
        new_root = layout_make_stack(SPLIT_VERTICAL, &panes);
    } else if (sv_eq_cstr(kind, "grid")) {
        int n = (int)panes.len;
        int rows = (int)ceil(sqrt((double)n));
        new_root = split_node_new();
        new_root->dir = SPLIT_HORIZONTAL;
        int idx = 0;
        while (idx < n) {
            int remaining_rows = rows - (int)new_root->children.len;
            int cols = (int)ceil((double)(n - idx) / imax(1, remaining_rows));
            const EdPaneList row = pane_list_view(&panes, (size_t)idx, (size_t)imin(idx + cols, n));
            array_push(&new_root->children,
                       row.len == 1 ? layout_make_leaf(&row.items[0]) : layout_make_stack(SPLIT_VERTICAL, &row));
            idx += cols;
        }
    } else if (sv_eq_cstr(kind, "spiral")) {
        new_root = ed_build_spiral_layout(e, &panes, true);
    }

    if (new_root) {
        // tab.root = std::move(new_root): the old tree is deleted.
        split_node_delete(tab->root);
        tab->root = new_root;
        tab->active_pane_id = panes.items[0].id;
    }
    // (else: unknown layout)
    for (size_t i = 0; i < panes.len; i++) editor_pane_free(&panes.items[i]);
    array_free(&panes);
}

void ed_tab_new(EditorState *e, StrView file_arg) {
    int buffer_id = file_arg.len == 0 ? ed_create_empty_buffer(e) : ed_find_or_create_buffer(e, file_arg, NULL);
    if (buffer_id < 0) return;
    ed_tab_new_with_buffer(e, buffer_id);
}

void ed_tab_new_with_buffer(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return;
    Pane pane;
    editor_pane_init(&pane);
    pane.id = e->next_pane_id_++;
    pane.buffer_id = buffer_id;
    ed_tab_new_with_pane(e, pane);
}

// Takes over `pane` (by value, as the C++ did).
void ed_tab_new_with_pane(EditorState *e, Pane pane) {
    Tab tab;
    editor_tab_init(&tab);
    tab.root = split_node_new();
    tab.root->dir = SPLIT_LEAF;
    tab.active_pane_id = pane.id;
    editor_pane_move(&tab.root->pane, &pane);
    tab.id = e->next_tab_id_++;

    Workspace *ws = ed_mutable_active_workspace(e);
    editor_workspace_insert_tab(ws, (size_t)ws->active_tab + 1, &tab);
    ws->active_tab++;
    ed_sync_mode_to_active_pane_buffer(e);
    editor_tab_free(&tab);
    editor_pane_free(&pane);
}

void ed_move_active_buffer_to_new_tab(EditorState *e) {
    if (e->float_node_) {
        str_set(&e->status_message_, SV_LIT("Close the floating pane before moving a buffer to a new tab"));
        return;
    }
    if (e->mode_ == EDITOR_MODE_SIDEBAR) ed_restore_from_overlay(e);

    Tab *source_tab = ed_active_tab(e);
    Pane *source = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, source);
    Pane moved;
    editor_pane_init(&moved);
    editor_pane_move(&moved, source);
    if (moved.buffer_tabs.len > 1) {
        // source = Pane{}
        editor_pane_free(source);
        editor_pane_init(source);
        source->id = e->next_pane_id_++;
        source->org_plain = moved.org_plain;
        const PaneBufferTabs swap_tabs = source->buffer_tabs;
        source->buffer_tabs = moved.buffer_tabs;
        moved.buffer_tabs = swap_tabs;
        array_remove(&source->buffer_tabs, (size_t)moved.buffer_tab_index);
        source->buffer_tab_index = imin(moved.buffer_tab_index, (int)source->buffer_tabs.len - 1);
        source->buffer_id = source->buffer_tabs.items[(size_t)source->buffer_tab_index];
        source_tab->active_pane_id = source->id;
    } else if (source_tab->root->dir == SPLIT_LEAF) {
        // Keep the source tab usable even when its only buffer moves.
        editor_pane_free(source);
        editor_pane_init(source);
        source->id = e->next_pane_id_++;
        source->buffer_id = ed_create_empty_buffer(e);
        source_tab->active_pane_id = source->id;
    } else {
        // Keep the moved pane's ID and its PDF/view state alive across the move.
        ed_remove_pane_node(e, &source_tab->root, moved.id);
        EdIntList remaining = ARRAY_INIT;
        ed_collect_leaves(e, source_tab->root, &remaining);
        source_tab->active_pane_id = remaining.items[0];
        array_free(&remaining);
    }

    buffer_tabs_set_one(&moved.buffer_tabs, moved.buffer_id);
    moved.buffer_tab_index = 0;
    ed_tab_new_with_pane(e, moved);
}

void ed_tab_delete(EditorState *e) {
    Workspace *ws = ed_mutable_active_workspace(e);
    if (ws->tabs.len <= 1) {
        str_set(&e->status_message_, SV_LIT("E784: Cannot close last tab page"));
        return;
    }
    editor_tab_free(&ws->tabs.items[(size_t)ws->active_tab]);
    array_remove(&ws->tabs, (size_t)ws->active_tab);
    if (ws->active_tab >= (int)ws->tabs.len) ws->active_tab = (int)ws->tabs.len - 1;
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_tab_next(EditorState *e) {
    Workspace *ws = ed_mutable_active_workspace(e);
    if (ws->tabs.len <= 1) return;
    ws->active_tab = (ws->active_tab + 1) % (int)ws->tabs.len;
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_tab_previous(EditorState *e) {
    Workspace *ws = ed_mutable_active_workspace(e);
    if (ws->tabs.len <= 1) return;
    int n = (int)ws->tabs.len;
    ws->active_tab = (ws->active_tab - 1 + n) % n;
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_buffer_next(EditorState *e) {
    if (e->buffers_.len <= 1) return;
    const int n = (int)e->buffers_.len;
    int next = ed_cur_pane(e)->buffer_id;
    // Bounded by n, not unbounded -- every buffer (including the current
    // one) could be `:bd`'d, in which case this just steps all the way
    // around back to where it started and SwitchToBufferForLua below is
    // a same-buffer no-op, matching BufferPrevious' own bound.
    for (int i = 0; i < n; i++) {
        next = (next + 1) % n;
        if (!ed_buffer_at(e, (size_t)next)->deleted && ed_buffer_in_active_workspace(e, next)) break;
    }
    ed_switch_to_buffer_for_lua(e, next);
}

void ed_buffer_previous(EditorState *e) {
    if (e->buffers_.len <= 1) return;
    const int n = (int)e->buffers_.len;
    int prev = ed_cur_pane(e)->buffer_id;
    for (int i = 0; i < n; i++) {
        prev = (prev - 1 + n) % n;
        if (!ed_buffer_at(e, (size_t)prev)->deleted && ed_buffer_in_active_workspace(e, prev)) break;
    }
    ed_switch_to_buffer_for_lua(e, prev);
}

// Click-to-switch (NVIM_PARITY_PLAN.md Phase 11 gap): jumps directly to a
// tab by index, unlike TabNext/TabPrevious's relative stepping -- what a
// mouse click on a specific tab box in the tab bar needs. Out-of-range
// indices are silently clamped rather than ignored, matching this file's
// existing tolerant style (e.g. TabDelete's active_tab clamp above) since
// the click hit-testing that calls this only ever passes a valid index
// anyway.
void ed_go_to_tab(EditorState *e, int index) {
    Workspace *ws = ed_mutable_active_workspace(e);
    if (ws->tabs.len == 0) return;
    ws->active_tab = imax(0, imin(index, (int)ws->tabs.len - 1));
}
