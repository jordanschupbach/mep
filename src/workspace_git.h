#ifndef MEP_WORKSPACE_GIT_H
#define MEP_WORKSPACE_GIT_H

// Pure helpers behind WORKSPACES_PLAN.md's git-worktree-backed workspaces:
// no Editor, no raylib, no process spawning -- just string/path logic, so
// mep-workspace-test (src/workspace_test.cpp) can exercise every branch
// without a display or a real repo. The Editor-side code that actually
// spawns `git worktree ...` through the job manager lives in editor.cpp.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "json.h"

#ifdef __cplusplus
extern "C" {
#endif

// One entry of `git worktree list --porcelain`.
typedef struct WorkspaceWorktree {
    Str path;    // absolute worktree path ("worktree <path>")
    Str head;    // commit sha ("HEAD <sha>"), "" for a bare entry
    Str branch;  // short branch name ("branch refs/heads/x" -> "x"), "" when detached/bare
    bool bare;
    bool detached;
    bool prunable;
    bool locked;
} WorkspaceWorktree;
typedef struct WorkspaceWorktrees {
    WorkspaceWorktree *items;
    size_t len, cap;
} WorkspaceWorktrees;
void workspace_worktrees_free(WorkspaceWorktrees *l);

// A workspace name doubles as a branch name and a directory name (decision
// 5), so it's restricted to [A-Za-z0-9._-]+, must not start with '.' or '-'
// (git refuses both as branch names; '-' also reads as a flag), and must not
// end in ".lock" or contain "..".
bool workspace_valid_name(StrView name);

// `<parent-of-repo>/<repo-basename>.worktrees/<ws-name>`, or
// `<override>/<ws-name>` when `override_dir` (mep.opt.worktree_dir) is
// non-empty -- a relative override is taken relative to `project_root`.
// Never normalises symlinks; callers pass an already-canonical root.
Str workspace_derive_worktree_dir(StrView project_root, StrView ws_name, StrView override_dir);

// Parses the blank-line-separated stanzas of `git worktree list
// --porcelain` (appends). Unknown attribute lines are ignored; a stanza
// without a `worktree` line is dropped.
void workspace_parse_worktree_list(StrView porcelain_text, WorkspaceWorktrees *out);

// Filesystem-safe basename of a project root ("mep" for "/home/x/src/mep",
// "root" for "/"), lowercase, non-[a-z0-9_-] runs collapsed to '-'.
Str workspace_project_slug(StrView root);

// Short (8 hex chars) stable hash of the canonical project path, so two
// projects that share a basename get distinct state files (decision 10).
Str workspace_project_hash(StrView root);

// `<data_dir>/workspaces/<slug>-<hash>.json` -- the per-project session file
// location (Phase 10). Does not create the directory.
Str workspace_state_path(StrView data_dir, StrView root);

// Shape check for one saved split-tree node (the `tabs[].root` written by
// Editor::SplitStateJson): a leaf carries a `pane` object with a known
// `kind`, and a split carries a non-empty `children` array. A `shares` entry
// only has to *be* an array -- a size that doesn't match `children` is what
// a save taken between a split and the next resize legitimately holds (see
// SplitNode::shares), so it is dropped at rebuild time, not rejected here.
// Checked up front, before any of the tree is rebuilt, so a truncated or
// hand-edited session file makes Editor::RestoreWorkspaceLayout decline the
// whole workspace and fall back to the default layout rather than leaving a
// half-built one on screen. Pure (no Editor, no filesystem) so
// workspace_test can cover the branches a real session file never reaches.
bool workspace_valid_state_tree(const JsonValue *node);

// The same check for a whole workspace's `tabs` array: non-empty, and every
// entry an object whose `root` passes workspace_valid_state_tree.
bool workspace_valid_state_tabs(const JsonValue *tabs);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

#include "base/cxx_shim.h"

struct WorktreeEntry {
    std::string path;
    std::string head;
    std::string branch;
    bool bare = false;
    bool detached = false;
    bool prunable = false;
    bool locked = false;
};

inline bool ValidWorkspaceName(const std::string &name) { return workspace_valid_name(mepc::sv(name)); }

inline std::string DeriveWorktreeDir(const std::string &project_root, const std::string &ws_name,
                                     const std::string &override_dir = "") {
    Str s = workspace_derive_worktree_dir(mepc::sv(project_root), mepc::sv(ws_name), mepc::sv(override_dir));
    return mepc::take_std(s);
}

inline std::vector<WorktreeEntry> ParseWorktreeList(const std::string &porcelain_text) {
    WorkspaceWorktrees l = {nullptr, 0, 0};
    workspace_parse_worktree_list(mepc::sv(porcelain_text), &l);
    std::vector<WorktreeEntry> out;
    out.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) {
        const WorkspaceWorktree &w = l.items[i];
        out.push_back(WorktreeEntry{mepc::to_std(w.path), mepc::to_std(w.head), mepc::to_std(w.branch), w.bare,
                                    w.detached, w.prunable, w.locked});
    }
    workspace_worktrees_free(&l);
    return out;
}

inline std::string ProjectSlug(const std::string &root) {
    Str s = workspace_project_slug(mepc::sv(root));
    return mepc::take_std(s);
}
inline std::string ProjectHash(const std::string &root) {
    Str s = workspace_project_hash(mepc::sv(root));
    return mepc::take_std(s);
}
inline std::string WorkspaceStatePath(const std::string &data_dir, const std::string &root) {
    Str s = workspace_state_path(mepc::sv(data_dir), mepc::sv(root));
    return mepc::take_std(s);
}

inline bool ValidWorkspaceStateTree(const Json &node) {
    JsonValue c = node.ToC();
    const bool ok = workspace_valid_state_tree(&c);
    json_free(&c);
    return ok;
}
inline bool ValidWorkspaceStateTabs(const Json &tabs) {
    JsonValue c = tabs.ToC();
    const bool ok = workspace_valid_state_tabs(&c);
    json_free(&c);
    return ok;
}
#endif

#endif  // MEP_WORKSPACE_GIT_H
