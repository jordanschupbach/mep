#ifndef MEP_GIT_OPS_H
#define MEP_GIT_OPS_H

// Internal: the write-side commands (add/reset/rm/commit/branch/checkout/
// clean/stash/worktree/merge --ff). Each returns git's exit code and
// appends git-shaped stdout/stderr text to `o`.

#include <stdbool.h>

#include "base/str.h"
#include "git/git.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GitOut {
    Str out, err;
} GitOut;

int git_op_add(GitRepo *repo, bool all, const StrList *paths, bool force, GitOut *o);
int git_op_rm(GitRepo *repo, bool cached, bool recursive, bool force, const StrList *paths, GitOut *o);
int git_op_reset(GitRepo *repo, StrView rev, const StrList *paths, bool hard, GitOut *o);

typedef struct GitCommitOptions {
    Str message;
    bool have_message;
    Str message_file;
    Str cleanup;  // strip | whitespace | verbatim | default
    bool amend, allow_empty, no_verify, all;
} GitCommitOptions;
void git_commit_options_init(GitCommitOptions *co);  // cleanup "default"
void git_commit_options_free(GitCommitOptions *co);
int git_op_commit(GitRepo *repo, const GitCommitOptions *co, GitOut *o);

int git_op_branch_create(GitRepo *repo, StrView name, StrView start, bool force, GitOut *o);
int git_op_branch_delete(GitRepo *repo, const StrList *names, bool force, GitOut *o);
int git_op_checkout(GitRepo *repo, StrView target, bool detach, GitOut *o);
int git_op_checkout_new_branch(GitRepo *repo, StrView name, StrView start, GitOut *o);
int git_op_checkout_paths(GitRepo *repo, StrView tree_ish, const StrList *paths, GitOut *o);
int git_op_clean(GitRepo *repo, bool force, bool dirs, bool dry_run, int force_count, const StrList *paths, GitOut *o);
int git_op_stash_push(GitRepo *repo, bool include_untracked, StrView message, GitOut *o);
int git_op_stash_apply(GitRepo *repo, StrView ref, bool pop, GitOut *o, bool *need_cli);
int git_op_stash_drop(GitRepo *repo, StrView ref, GitOut *o);
int git_op_stash_show(GitRepo *repo, StrView ref, bool patch, bool stat, GitOut *o);
int git_op_stash_list(GitRepo *repo, StrView format, GitOut *o);
int git_op_worktree_add(GitRepo *repo, StrView path, StrView commitish, StrView new_branch, bool detach, bool force,
                        GitOut *o);
int git_op_worktree_list(GitRepo *repo, bool porcelain, GitOut *o);
int git_op_worktree_remove(GitRepo *repo, StrView path, int force, GitOut *o);
int git_op_worktree_prune(GitRepo *repo, GitOut *o);
// Fast-forward (or already-up-to-date) merge; sets *need_cli for anything else.
int git_op_merge_fast_forward(GitRepo *repo, StrView target, bool ff_only, GitOut *o, bool *need_cli);

// Long-format `git status` (what `git status` prints with no options); appends.
void git_long_status(GitRepo *repo, const GitStatusResult *st, Str *out);

#ifdef __cplusplus
}
#endif

#endif
