#include "editor_layout_state.h"
#include "editor_state.h"
#include "base/mem.h"

#include <float.h>
#include <math.h>

void editor_pane_init(Pane *pane) {
    *pane = (Pane){
        .visible_lines = 1,
        .scroll_follow_last_cursor_row = -1,
        .scroll_catchup_last_time = -1.0,
        .scroll_sub_row = -1,
        .virt_row = -1,
    };
}

void editor_pane_free(Pane *pane) {
    array_free(&pane->buffer_tabs);
    array_free(&pane->jumplist);
}

void editor_pane_copy(Pane *pane, const Pane *source) {
    if (pane == source) return;

    Pane copy = *source;
    copy.buffer_tabs = (PaneBufferTabs)ARRAY_INIT;
    copy.jumplist = (PaneJumpList)ARRAY_INIT;
    for (size_t i = 0; i < source->buffer_tabs.len; ++i)
        array_push(&copy.buffer_tabs, source->buffer_tabs.items[i]);
    for (size_t i = 0; i < source->jumplist.len; ++i)
        array_push(&copy.jumplist, source->jumplist.items[i]);

    editor_pane_free(pane);
    *pane = copy;
}

void editor_pane_move(Pane *pane, Pane *source) {
    if (pane == source) return;
    editor_pane_free(pane);
    *pane = *source;
    source->buffer_tabs = (PaneBufferTabs)ARRAY_INIT;
    source->jumplist = (PaneJumpList)ARRAY_INIT;
}

void editor_pane_replace_buffer(Pane *pane, int buffer_id) {
    pane->buffer_id = buffer_id;
    pane->cursor = (CursorPos){0, 0};
    pane->scroll_row = 0;
    array_clear(&pane->buffer_tabs);
    array_push(&pane->buffer_tabs, buffer_id);
    pane->buffer_tab_index = 0;
}

static void split_node_delete(SplitNode *node) {
    editor_split_clear_children(node);
    editor_pane_free(&node->pane);
    free(node);
}

void editor_split_clear_children(SplitNode *node) {
    for (size_t i = 0; i < node->children.len; ++i)
        split_node_delete(node->children.items[i]);
    array_free(&node->children);
    array_free(&node->shares);
}

SplitNode *editor_split_find(SplitNode *node, int pane_id) {
    if (!node) return NULL;
    if (node->dir == SPLIT_LEAF) return node->pane.id == pane_id ? node : NULL;
    for (size_t i = 0; i < node->children.len; ++i) {
        SplitNode *found = editor_split_find(node->children.items[i], pane_id);
        if (found) return found;
    }
    return NULL;
}

int editor_split_find_buffer(const SplitNode *node, int buffer_id) {
    if (!node) return -1;
    if (node->dir == SPLIT_LEAF) return node->pane.buffer_id == buffer_id ? node->pane.id : -1;
    for (size_t i = 0; i < node->children.len; ++i) {
        const int found = editor_split_find_buffer(node->children.items[i], buffer_id);
        if (found >= 0) return found;
    }
    return -1;
}

bool editor_split_remove_pane(SplitNode **root, int pane_id) {
    SplitNode *node = *root;
    for (size_t i = 0; i < node->children.len; ++i) {
        SplitNode **slot = &node->children.items[i];
        SplitNode *child = *slot;
        if (child->dir == SPLIT_LEAF) {
            if (child->pane.id != pane_id) continue;
            split_node_delete(child);
            array_remove(&node->children, i);
            if (node->children.len == 1) {
                *root = array_pop(&node->children);
                split_node_delete(node);
            }
            return true;
        }
        if (editor_split_remove_pane(slot, pane_id)) return true;
    }
    return false;
}

static bool split_visible(const SplitNode *node) {
    if (node->dir == SPLIT_LEAF) return !node->pane.hidden;
    for (size_t i = 0; i < node->children.len; ++i) {
        if (split_visible(node->children.items[i])) return true;
    }
    return false;
}

void editor_split_visible_children(const SplitNode *node, VisibleSplitChildrenList *out) {
    const size_t n = node->children.len;
    array_clear(out);
    if (!n) return;

    const bool has_shares = node->shares.len == n;
    float visible_total = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        if (!split_visible(node->children.items[i])) continue;
        const float share = has_shares ? node->shares.items[i] : 1.0f / (float)n;
        array_push(out, ((VisibleSplitChild){(int)i, share}));
        visible_total += share;
    }
    // Preserve the exact split shares when no child is hidden.
    if (out->len < n && visible_total > 0.0f) {
        for (size_t i = 0; i < out->len; ++i)
            out->items[i].share /= visible_total;
    }
}

void editor_split_compute_rects(const SplitNode *node, float x0, float y0, float x1, float y1, PaneRectList *out) {
    if (node->dir == SPLIT_LEAF) {
        if (!node->pane.hidden) array_push(out, ((PaneRect){node->pane.id, x0, y0, x1, y1}));
        return;
    }
    VisibleSplitChildrenList visible = ARRAY_INIT;
    editor_split_visible_children(node, &visible);
    const bool horizontal = node->dir == SPLIT_HORIZONTAL;
    const float end = horizontal ? y1 : x1;
    const float extent = end - (horizontal ? y0 : x0);
    float start = horizontal ? y0 : x0;
    for (size_t i = 0; i < visible.len; ++i) {
        const VisibleSplitChild child = visible.items[i];
        const float next = i + 1 == visible.len ? end : start + extent * child.share;
        const SplitNode *subtree = node->children.items[child.index];
        if (horizontal) editor_split_compute_rects(subtree, x0, start, x1, next, out);
        else editor_split_compute_rects(subtree, start, y0, next, y1, out);
        start = next;
    }
    array_free(&visible);
}

void editor_tab_init(Tab *tab) {
    *tab = (Tab){.maximized_pane_id = -1};
}

void editor_tab_clear_saved_shares(Tab *tab) {
    for (size_t i = 0; i < tab->maximize_saved_shares.len; ++i)
        array_free(&tab->maximize_saved_shares.items[i]);
    array_clear(&tab->maximize_saved_shares);
}

void editor_tab_free(Tab *tab) {
    if (tab->root) split_node_delete(tab->root);
    tab->root = NULL;
    str_free(&tab->maximize_signature);
    editor_tab_clear_saved_shares(tab);
    array_free(&tab->maximize_saved_shares);
}

void editor_tab_move(Tab *tab, Tab *source) {
    if (tab == source) return;
    editor_tab_free(tab);
    *tab = *source;
    editor_tab_init(source);
}

static void snapshot_shares(const SplitNode *node, TabSavedShares *out) {
    if (node->dir == SPLIT_LEAF) return;
    SplitShares shares = ARRAY_INIT;
    for (size_t i = 0; i < node->shares.len; ++i)
        array_push(&shares, node->shares.items[i]);
    array_push(out, shares);
    for (size_t i = 0; i < node->children.len; ++i)
        snapshot_shares(node->children.items[i], out);
}

void editor_tab_snapshot_shares(Tab *tab) {
    editor_tab_clear_saved_shares(tab);
    if (tab->root) snapshot_shares(tab->root, &tab->maximize_saved_shares);
}

static void restore_shares(SplitNode *node, TabSavedShares *saved, size_t *index) {
    if (node->dir == SPLIT_LEAF) return;
    if (*index < saved->len) {
        SplitShares *shares = &saved->items[*index];
        array_free(&node->shares);
        node->shares = *shares;
        *shares = (SplitShares)ARRAY_INIT;
    }
    ++*index;
    for (size_t i = 0; i < node->children.len; ++i)
        restore_shares(node->children.items[i], saved, index);
}

void editor_tab_restore_shares(Tab *tab) {
    size_t index = 0;
    if (tab->root) restore_shares(tab->root, &tab->maximize_saved_shares, &index);
}

void editor_workspace_init(Workspace *workspace) {
    *workspace = (Workspace){0};
}

void editor_workspace_free(Workspace *workspace) {
    for (size_t i = 0; i < workspace->tabs.len; ++i)
        editor_tab_free(&workspace->tabs.items[i]);
    array_free(&workspace->tabs);
    str_free(&workspace->name);
    str_free(&workspace->root);
    str_free(&workspace->branch);
}

void editor_workspace_move(Workspace *workspace, Workspace *source) {
    if (workspace == source) return;
    editor_workspace_free(workspace);
    *workspace = *source;
    editor_workspace_init(source);
}

void editor_workspace_insert_tab(Workspace *workspace, size_t index, Tab *tab) {
    const Tab moved = *tab;
    editor_tab_init(tab);
    array_insert(&workspace->tabs, index, moved);
}

void editor_project_init(Project *project) {
    *project = (Project){0};
}

void editor_project_free(Project *project) {
    for (size_t i = 0; i < project->workspaces.len; ++i)
        editor_workspace_free(&project->workspaces.items[i]);
    array_free(&project->workspaces);
    str_free(&project->name);
    str_free(&project->root);
    str_free(&project->git_toplevel);
}

void editor_project_move(Project *project, Project *source) {
    if (project == source) return;
    editor_project_free(project);
    *project = *source;
    editor_project_init(source);
}

void editor_project_add_workspace(Project *project, Workspace *workspace) {
    const Workspace moved = *workspace;
    editor_workspace_init(workspace);
    array_push(&project->workspaces, moved);
}

void editor_layout_add_project(EditorState *editor, Project *project) {
    const Project moved = *project;
    editor_project_init(project);
    array_push(&editor->projects_, moved);
}

void editor_layout_free(EditorState *editor) {
    if (editor->float_node_) split_node_delete(editor->float_node_);
    editor->float_node_ = NULL;
    for (size_t i = 0; i < editor->projects_.len; ++i)
        editor_project_free(&editor->projects_.items[i]);
    array_free(&editor->projects_);
}

static SplitNode *split_node_new(SplitDir dir) {
    SplitNode *node = xmalloc(sizeof *node);
    *node = (SplitNode){.dir = dir};
    editor_pane_init(&node->pane);
    return node;
}

static void split_set_pair(SplitNode *split, SplitNode *original, SplitNode *added, bool added_first) {
    array_push(&split->children, added_first ? added : original);
    array_push(&split->children, added_first ? original : added);
}

void editor_split_leaf(SplitNode *leaf, SplitDir dir, int pane_id, int buffer_id,
                       bool inherit_view, bool seed_buffer_tab, bool new_pane_first) {
    SplitNode *original = split_node_new(SPLIT_LEAF);
    SplitNode *added = split_node_new(SPLIT_LEAF);
    added->pane.id = pane_id;
    added->pane.buffer_id = buffer_id;
    added->pane.org_plain = leaf->pane.org_plain;
    if (seed_buffer_tab) array_push(&added->pane.buffer_tabs, buffer_id);
    if (inherit_view) {
        added->pane.cursor = leaf->pane.cursor;
        added->pane.scroll_row = leaf->pane.scroll_row;
    }

    editor_pane_move(&original->pane, &leaf->pane);
    editor_pane_init(&leaf->pane);
    leaf->dir = dir;
    for (size_t i = 0; i < leaf->children.len; ++i)
        split_node_delete(leaf->children.items[i]);
    array_clear(&leaf->children);
    if (seed_buffer_tab) array_clear(&leaf->shares);
    split_set_pair(leaf, original, added, new_pane_first);
}

void editor_tab_split_root(Tab *tab, SplitDir dir, int pane_id, int buffer_id, float share, bool new_pane_first) {
    SplitNode *added = split_node_new(SPLIT_LEAF);
    added->pane.id = pane_id;
    editor_pane_replace_buffer(&added->pane, buffer_id);
    SplitNode *root = split_node_new(dir);
    split_set_pair(root, tab->root, added, new_pane_first);
    array_push(&root->shares, new_pane_first ? share : 1.0f - share);
    array_push(&root->shares, new_pane_first ? 1.0f - share : share);
    tab->root = root;
    tab->active_pane_id = pane_id;
}

typedef struct PaneNeighbor {
    int id;
    float overlap;
    float distance;
} PaneNeighbor;

int editor_tab_find_neighbor(const Tab *tab, int pane_id, StrView direction) {
    const bool horizontal = sv_eq_cstr(direction, "left") || sv_eq_cstr(direction, "right");
    const bool backwards = sv_eq_cstr(direction, "left") || sv_eq_cstr(direction, "up");
    if (!horizontal && !backwards && !sv_eq_cstr(direction, "down")) return -1;
    if (!tab->root) return -1;

    const float eps = 0.001f;
    PaneRectList rects = ARRAY_INIT;
    editor_split_compute_rects(tab->root, 0.0f, 0.0f, 1.0f, 1.0f, &rects);
    const PaneRect *current = NULL;
    for (size_t i = 0; i < rects.len; ++i) {
        if (rects.items[i].pane_id == pane_id) current = &rects.items[i];
    }
    if (!current) {
        array_free(&rects);
        return -1;
    }

    typedef ARRAY(PaneNeighbor) PaneNeighbors;
    PaneNeighbors neighbors = ARRAY_INIT;
    float min_distance = FLT_MAX;
    for (size_t i = 0; i < rects.len; ++i) {
        const PaneRect *candidate = &rects.items[i];
        if (candidate->pane_id == pane_id) continue;
        const float overlap = horizontal
            ? fminf(candidate->y1, current->y1) - fmaxf(candidate->y0, current->y0)
            : fminf(candidate->x1, current->x1) - fmaxf(candidate->x0, current->x0);
        const float near_edge = horizontal
            ? (backwards ? candidate->x1 : candidate->x0)
            : (backwards ? candidate->y1 : candidate->y0);
        const float from_edge = horizontal
            ? (backwards ? current->x0 : current->x1)
            : (backwards ? current->y0 : current->y1);
        const bool in_direction = backwards ? near_edge <= from_edge + eps : near_edge >= from_edge - eps;
        if (overlap <= eps || !in_direction) continue;
        const float distance = backwards ? from_edge - near_edge : near_edge - from_edge;
        array_push(&neighbors, ((PaneNeighbor){candidate->pane_id, overlap, distance}));
        min_distance = fminf(min_distance, distance);
    }
    array_free(&rects);

    // Prefer nearby edges, then the largest overlap among candidates at that edge.
    int best = -1;
    float best_overlap = 0.0f;
    for (size_t i = 0; i < neighbors.len; ++i) {
        const PaneNeighbor candidate = neighbors.items[i];
        if (candidate.distance > min_distance + eps) continue;
        if (best < 0 || candidate.overlap > best_overlap + eps) {
            best = candidate.id;
            best_overlap = candidate.overlap;
        }
    }
    array_free(&neighbors);
    return best;
}
