#ifndef MEP_EDITOR_LAYOUT_STATE_H
#define MEP_EDITOR_LAYOUT_STATE_H

#include "base/array.h"
#include "base/str.h"

#include <stdbool.h>



typedef struct CursorPos {
    int row /* default: 0 */;
    int col /* default: 0 */;
} CursorPos;

// One entry in a Pane's jumplist (Ctrl-O/Ctrl-I) -- unlike the single-slot
// ``/'' mechanism (Buffer::last_jump_from), the jumplist can span multiple
// buffers, so each entry records which one it belongs to.
typedef struct JumpEntry {
    int buffer_id /* default: 0 */;
    CursorPos pos;
} JumpEntry;

typedef ARRAY(int) PaneBufferTabs;
typedef ARRAY(JumpEntry) PaneJumpList;

typedef struct Pane {
    int id;
    int buffer_id;
    CursorPos cursor;
    CursorPos visual_anchor;
    int scroll_row;
    // <leader>otr: this pane shows an org buffer as the file's own text --
    // no concealment, no scaled headlines, no images/LaTeX/block cards/
    // laid-out tables. Per *pane* rather than per editor (the way the
    // eight ot* toggles beside it are) so the same file can be raw source
    // in one split and a rendered document in another; a split inherits
    // it from the pane it split off. Never read directly -- every gate
    // asks ed_pane_org_plain(pane), which is also what makes it a
    // no-op on a buffer that isn't org.
    bool org_plain;
    // Set each frame by ed_update_scroll_for_pane (called once per rendered
    // pane from the UI, the only place that knows pixel geometry) so H/M/L
    // have something to work with without the editor core needing to know
    // anything about rendering.
    int visible_lines;
    // Also set each frame by DrawPane (via ed_set_pane_text_cols): how
    // many monospace columns of text fit between this pane's gutter and its
    // right edge, regardless of :set wrap. Read back through
    // ed_text_cols_for_buffer / mep.buffer_text_cols so Lua-rendered buffers
    // (kBuiltinLanguageUiR's Help tab) can hard-wrap prose with hanging
    // indents to the pane's real width instead of a guessed one. 0 until
    // first drawn.
    int text_cols;
    // Per-pane buffer tabs (NVIM_PARITY_PLAN.md Part III Phase 14): buffer
    // ids opened in *this* pane, cycled independently of sibling panes and
    // distinct from the top-level tab bar (Tab). Lazily (re)seeded from
    // `buffer_id` by ed_ensure_buffer_tab_seeded() wherever it might be
    // stale, rather than kept in sync at every `buffer_id` assignment site.
    PaneBufferTabs buffer_tabs;
    int buffer_tab_index;

    // Full jumplist (Ctrl-O/Ctrl-I), per-window like Vim's own -- distinct
    // from Buffer::last_jump_from (the single-slot ``/'' mechanism), which
    // stays as-is. `jumplist_index` follows Vim's own list+index model:
    // it's the index of the entry Ctrl-I would go to next, so it normally
    // sits at jumplist.size() ("live", nothing to go forward to) and
    // decrements/increments as Ctrl-O/Ctrl-I are pressed. See ed_push_jump/
    // ed_jump_list_back/ed_jump_list_forward for the exact semantics.
    PaneJumpList jumplist;
    int jumplist_index;

    // Last cursor.row ed_update_scroll_for_pane saw (-1 = never run
    // yet). Lets it tell "the cursor itself moved a lot this frame" (G,
    // gg, a search, a counted motion) from "the cursor barely moved but
    // scroll_row suddenly needs to move a lot anyway" (stepping onto/off
    // an org inline image or LaTeX fragment, which claim many visual
    // slots for one buffer row -- OrgImageLayoutFor) -- see
    // UpdateScrollForPane's own comment for how this drives its
    // smoothing.
    int scroll_follow_last_cursor_row;

    // Whole rows of view catch-up ed_update_scroll_for_pane has
    // *earned* but not yet spent, and the GetTime() it last topped this
    // up at (-1 = never). Only ever nonzero while sliding through a
    // LaTeX fragment, the one catch-up that is still paced rather than
    // snapped -- see the pacing block in UpdateScrollForPane for why a
    // budget accrued over elapsed time is the only form of this that
    // isn't secretly a function of the display's refresh rate.
    double scroll_catchup_budget;
    double scroll_catchup_last_time;

    // Sub-row scroll offset (TODO.org "smooth scroll"): how many of
    // `scroll_row`'s own visual slots are scrolled off above the top of
    // the pane. Almost always 0 -- an ordinary row is one slot tall, so
    // there is nothing to be part-way through -- and nonzero only while
    // the view is sliding over a tall org inline image, which claims as
    // many slots as the figure is line-heights tall (OrgImageLayoutFor).
    // ed_scroll_figure_step advances it by one slot per j/k so a
    // figure taller than the pane scrolls past one line at a time instead
    // of being skipped whole by a single row step; DrawPane
    // applies it once, as a shift of its whole slot grid, so none of the
    // four slot-counting walkers has to learn about a partial top row.
    int scroll_sub;
    // The row `scroll_sub` was measured against. A sub-row offset only
    // means anything paired with the row it is an offset *into*, and
    // plenty of code moves `scroll_row` on its own (gg, a search, Ctrl-D,
    // a buffer switch -- every `scroll_row = 0` in the editor), so
    // ed_update_scroll_for_pane drops a stale offset rather than applying it to
    // whatever row the view landed on.
    int scroll_sub_row;
    // The line of a rendered mepml \toc/\bibliography block the cursor is
    // on (ed_virtual_line_step): `virt_line` counts from the block's
    // first generated line and only means anything while the cursor is on
    // `virt_row` (ed_update_scroll_for_pane forgets it once the cursor leaves).
    int virt_row;
    int virt_line;
    // The soft-wrap budget (DrawPane's own `wrap_cols`) as of this pane's
    // last render, recorded by ed_update_scroll_for_pane. Key handling --
    // ed_scroll_figure_step and the mouse wheel -- has to count visual slots
    // too, and unlike the render path it has no pixel geometry of its own
    // to derive the budget from. 0 (wrap off) until first drawn, matching
    // the UI's own "wrap_cols <= 0 means wrap is off" convention.
    int wrap_cols;
    // mod1+Shift+s (ed_toggle_all_sidebars): a sidebar pane taken off
    // screen without leaving the split tree, so showing it again puts it
    // back exactly where it was even if the panes around it were split,
    // closed or resized meanwhile. Every layout pass skips hidden leaves
    // (VisibleSplitChildren), which is all that hiding is. Runtime only.
    bool hidden;
} Pane;

// A pane's position within its tab, normalized to [0,1]. Derived purely
// from the split tree (every split divides its rect into equal shares),
// so directional pane navigation needs no pixel geometry from the UI.
typedef struct PaneRect {
    int pane_id /* default: 0 */;
    float x0 /* default: 0 */, y0 /* default: 0 */;
    float x1 /* default: 0 */, y1 /* default: 0 */;
} PaneRect;

typedef enum SplitDir { SPLIT_LEAF, SPLIT_HORIZONTAL, SPLIT_VERTICAL } SplitDir;

typedef struct SplitNode SplitNode;
typedef ARRAY(SplitNode *) SplitChildren;
typedef ARRAY(float) SplitShares;

// Interior nodes arrange their children top to bottom or left to right.
struct SplitNode {
    SplitDir dir;
    Pane pane;
    SplitChildren children;
    // Shares are used only when their count matches the child count.
    SplitShares shares;
};

typedef struct VisibleSplitChild {
    int index;
    float share;
} VisibleSplitChild;

typedef ARRAY(VisibleSplitChild) VisibleSplitChildrenList;
typedef ARRAY(PaneRect) PaneRectList;

typedef ARRAY(SplitShares) TabSavedShares;

typedef struct Tab {
    // Runtime identity stays stable when tabs move.
    int id;
    SplitNode * root;
    int active_pane_id;
    // The pre-maximize shares only apply while the split-tree shape matches.
    int maximized_pane_id;
    Str maximize_signature;
    TabSavedShares maximize_saved_shares;
} Tab;

typedef ARRAY(Tab) LayoutTabs;

// Project > Workspace > Tab. IDs remain stable when the arrays reorder.
typedef struct Workspace {
    int id;
    Str name;
    Str root;
    Str branch;
    bool primary;
    bool creating;
    bool git_dirty;
    bool layout_restored;
    LayoutTabs tabs;
    int active_tab;
} Workspace;

typedef ARRAY(Workspace) LayoutWorkspaces;

typedef struct Project {
    int id;
    Str name;
    Str root;
    bool is_git;
    Str git_toplevel;
    LayoutWorkspaces workspaces;
    int active_workspace;
} Project;

typedef ARRAY(Project) LayoutProjects;


void editor_pane_init(Pane *pane);
void editor_pane_free(Pane *pane);
void editor_pane_copy(Pane *pane, const Pane *source);
void editor_pane_move(Pane *pane, Pane *source);
void editor_pane_replace_buffer(Pane *pane, int buffer_id);

void editor_split_clear_children(SplitNode *node);
SplitNode *editor_split_find(SplitNode *node, int pane_id);
int editor_split_find_buffer(const SplitNode *node, int buffer_id);
bool editor_split_remove_pane(SplitNode **root, int pane_id);
void editor_split_visible_children(const SplitNode *node, VisibleSplitChildrenList *out);
void editor_split_compute_rects(const SplitNode *node, float x0, float y0, float x1, float y1, PaneRectList *out);

void editor_split_leaf(SplitNode *leaf, SplitDir dir, int pane_id, int buffer_id,
                       bool inherit_view, bool seed_buffer_tab, bool new_pane_first);
void editor_tab_split_root(Tab *tab, SplitDir dir, int pane_id, int buffer_id, float share, bool new_pane_first);
int editor_tab_find_neighbor(const Tab *tab, int pane_id, StrView direction);
void editor_tab_init(Tab *tab);
void editor_tab_free(Tab *tab);
void editor_tab_move(Tab *tab, Tab *source);
void editor_tab_clear_saved_shares(Tab *tab);
void editor_tab_snapshot_shares(Tab *tab);
void editor_tab_restore_shares(Tab *tab);

struct EditorState;
void editor_workspace_init(Workspace *workspace);
void editor_workspace_free(Workspace *workspace);
void editor_workspace_move(Workspace *workspace, Workspace *source);
void editor_workspace_insert_tab(Workspace *workspace, size_t index, Tab *tab);
void editor_project_init(Project *project);
void editor_project_free(Project *project);
void editor_project_move(Project *project, Project *source);
void editor_project_add_workspace(Project *project, Workspace *workspace);
void editor_layout_add_project(struct EditorState *editor, Project *project);
void editor_layout_free(struct EditorState *editor);

#endif
