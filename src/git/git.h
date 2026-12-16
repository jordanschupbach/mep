#ifndef MEP_GIT_GIT_H
#define MEP_GIT_GIT_H

// mep::git -- an in-house implementation of the *local* half of git
// (DEPENDENCY_REMOVAL_PLAN.md Phase 4): repository discovery, the object
// database (loose objects + packfiles with deltas), refs and reflogs,
// config, the index, status, diff, log/graph, and the write operations
// mep's git UI uses (add/reset/commit/branch/checkout/stash/clean/
// worktree, fast-forward merge).
//
// Network operations (fetch/pull/push/clone) are deliberately NOT here:
// they need TLS/SSH and stay on the git CLI until Phases 2/3 land. So do
// non-fast-forward merges and rebases (cli.c runs the git CLI for those
// from the worker thread, see git_run_command).
//
// Everything here is plain blocking code with no Editor/Lua/job manager
// dependency, so mep-git-test can exercise it directly; git_job.c is the
// thin layer that runs it on a job task thread.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/map.h"
#include "base/str.h"

// A cancellation poll (NULL: never cancelled).
typedef struct GitCancel {
    bool (*is_cancelled)(void *ctx);
    void *ctx;
} GitCancel;
bool git_cancelled(const GitCancel *c);

// ---------------------------------------------------------------- objects

typedef struct GitOid {
    uint8_t b[20];
} GitOid;

typedef struct GitOids {
    GitOid *items;
    size_t len, cap;
} GitOids;

bool git_oid_is_null(const GitOid *o);
bool git_oid_eq(const GitOid *a, const GitOid *b);
int git_oid_cmp(const GitOid *a, const GitOid *b);
/** @brief 40 hex digits plus a NUL into `out`. */
void git_oid_hex(const GitOid *o, char out[41]);
/** @brief Appends the 40 hex digits to `out`. */
void git_oid_append_hex(Str *out, const GitOid *o);
/** @brief Parses 40 hex digits (bytes are written as they parse, as the C++ did). */
bool git_oid_from_hex(StrView hex, GitOid *out);
/** @brief The oid's 20 bytes as a map key. */
StrView git_oid_key(const GitOid *o);

typedef enum GitObjType { GIT_OBJ_NONE = 0, GIT_OBJ_COMMIT = 1, GIT_OBJ_TREE = 2, GIT_OBJ_BLOB = 3, GIT_OBJ_TAG = 4 } GitObjType;
const char *git_type_name(GitObjType t);
GitObjType git_type_from_name(StrView name);

// The object id git gives `data` stored as an object of type `t`.
GitOid git_hash_object(GitObjType t, StrView data);

typedef struct GitSignature {
    Str name, email;
    int64_t time;
    int tz;      // minutes east of UTC
    Str tz_str;  // as written ("+0200")
} GitSignature;
void git_signature_free(GitSignature *s);
void git_signature_copy(GitSignature *dst, const GitSignature *src);
bool git_parse_signature(StrView line, GitSignature *out);
void git_format_signature(Str *out, const GitSignature *s);  // appends
void git_format_tz(Str *out, int minutes);                   // appends

typedef struct GitCommit {
    GitOid tree;
    GitOids parents;
    GitSignature author, committer;
    Str encoding;
    Str message;  // everything after the header's blank line
} GitCommit;
void git_commit_init(GitCommit *c);
void git_commit_free(GitCommit *c);
bool git_parse_commit(StrView data, GitCommit *out);
void git_serialize_commit(Str *out, const GitCommit *c);  // appends
void git_commit_subject(Str *out, StrView message);       // git's %s: first paragraph, lines joined by ' ' (appends)
void git_commit_body(Str *out, StrView message);          // git's %b (appends)

typedef struct GitTreeEntry {
    uint32_t mode;
    Str name;
    GitOid oid;
} GitTreeEntry;
typedef struct GitTreeEntries {
    GitTreeEntry *items;
    size_t len, cap;
} GitTreeEntries;
bool git_tree_entry_is_tree(const GitTreeEntry *e);
void git_tree_entries_free(GitTreeEntries *e);
void git_tree_entries_clear(GitTreeEntries *e);
void git_tree_entries_push(GitTreeEntries *e, uint32_t mode, StrView name, const GitOid *oid);
bool git_parse_tree(StrView data, GitTreeEntries *out);
// Sorts `entries` in git's tree order (directories compare as if suffixed by '/') and appends the tree.
void git_serialize_tree(Str *out, GitTreeEntries *entries);
// A flattened tree: entries named by their full path, sorted by path (bytewise).
void git_tree_map_sort(GitTreeEntries *m);
const GitTreeEntry *git_tree_map_find(const GitTreeEntries *m, StrView path);

typedef struct GitTag {
    GitOid object;
    GitObjType type;
    Str name;
    GitSignature tagger;
    bool has_tagger;
    Str message;
} GitTag;
void git_tag_free(GitTag *t);
bool git_parse_tag(StrView data, GitTag *out);

// ---------------------------------------------------------------- config

typedef struct GitConfigEntry {
    Str key;  // "section.subsection.name": section and name lowercased
    Str value;
    bool has_value;
} GitConfigEntry;
typedef struct GitConfig {
    GitConfigEntry *items;
    size_t len, cap;
    Str git_dir;  // for includeIf gitdir:
} GitConfig;
void git_config_init(GitConfig *c);
void git_config_free(GitConfig *c);
// Loads the standard set: system, global (XDG + ~/.gitconfig), repo
// `config`, and `config.worktree` when extensions.worktreeConfig is on.
void git_config_load_standard(GitConfig *c, StrView common_dir, StrView git_dir);
bool git_config_load_file(GitConfig *c, const char *path, int depth);
/** @brief The last value of `key`, or NULL. */
const Str *git_config_get(const GitConfig *c, StrView key);
void git_config_get_all(const GitConfig *c, StrView key, StrList *out);  // appends
bool git_config_get_bool(const GitConfig *c, StrView key, bool def);
int64_t git_config_get_int(const GitConfig *c, StrView key, int64_t def);
Str git_config_canonical_key(StrView key);
// Edits a config *file* in place, the way `git config` does: replaces the
// last occurrence of `key` (or appends to its section, creating it).
bool git_config_set(const char *file, StrView key, StrView value, Str *err);
// Removes `[section "sub"]` and everything in it (git branch -D does this).
bool git_config_remove_section(const char *file, StrView section, StrView subsection);

// ---------------------------------------------------------------- refs

typedef struct GitRefEntry {
    Str name;
    GitOid oid;  // resolved target
    Str symref;  // non-empty for a symbolic ref: its immediate target
} GitRefEntry;
typedef struct GitRefEntries {
    GitRefEntry *items;
    size_t len, cap;
} GitRefEntries;
void git_ref_entries_free(GitRefEntries *r);

typedef struct GitReflogEntry {
    GitOid old_oid, new_oid;
    GitSignature who;
    Str message;
} GitReflogEntry;
typedef struct GitReflogEntries {
    GitReflogEntry *items;
    size_t len, cap;
} GitReflogEntries;
void git_reflog_entries_free(GitReflogEntries *r);

// ---------------------------------------------------------------- repo

typedef struct GitOdb GitOdb;

typedef struct GitRepo {
    Str git_dir, common_dir, work_tree, prefix;
    GitConfig config;
    GitOdb *odb;
    bool packed_loaded;
    StrMap packed;         // ref name -> GitOid
    StrMap packed_peeled;  // ref name -> GitOid
    int default_abbrev;
} GitRepo;

// Finds the repository containing `start` (a directory), the way git does:
// walks up looking for `.git` (a directory or a `gitdir:` file), honouring
// GIT_DIR / GIT_WORK_TREE / GIT_CEILING_DIRECTORIES. NULL with `*err` set.
GitRepo *git_repo_discover(StrView start, Str *err);
void git_repo_free(GitRepo *r);
// WorkTree is "" for a bare repo; Prefix is the starting directory relative
// to it, with a trailing '/' (or "" at the top).
bool git_repo_is_bare(const GitRepo *r);
void git_repo_reload_config(GitRepo *r);
Str git_repo_index_file(const GitRepo *r);
// The main worktree's path.
Str git_repo_main_work_tree(const GitRepo *r);

// Objects (`data` replaced).
bool git_repo_read(GitRepo *r, const GitOid *oid, GitObjType *type, Str *data);
bool git_repo_read_type(GitRepo *r, const GitOid *oid, GitObjType *type);
bool git_repo_has(GitRepo *r, const GitOid *oid);
bool git_repo_write(GitRepo *r, GitObjType type, StrView data, GitOid *out, Str *err);
bool git_repo_read_commit(GitRepo *r, const GitOid *oid, GitCommit *out);
bool git_repo_read_tree(GitRepo *r, const GitOid *oid, GitTreeEntries *out);
bool git_repo_read_blob(GitRepo *r, const GitOid *oid, Str *out);
// Peels tags and commits down to a tree id.
bool git_repo_peel_to_tree(GitRepo *r, const GitOid *oid, GitOid *tree);
bool git_repo_peel_to_commit(GitRepo *r, const GitOid *oid, GitOid *commit);
// Flattens a tree recursively into a path-sorted map (blobs, symlinks and
// gitlinks; never trees). Appends; call git_tree_map_sort after.
bool git_repo_flatten_tree(GitRepo *r, const GitOid *tree, GitTreeEntries *out, StrView prefix);
// Flattens and sorts into a fresh map.
bool git_repo_flatten_tree_map(GitRepo *r, const GitOid *tree, GitTreeEntries *out);

// Abbreviation: git's core.abbrev (auto = from the approximate object count,
// min 7), extended until unique.
int git_repo_default_abbrev(GitRepo *r);
void git_repo_abbrev(GitRepo *r, Str *out, const GitOid *oid, int len);  // appends
// Resolves a hex prefix (>= 4 chars). False if none or ambiguous.
bool git_repo_resolve_prefix(GitRepo *r, StrView hex, GitOid *out, bool *ambiguous);

// Refs. One level: on success either `oid` is set, or `symref` names the target.
bool git_repo_read_ref_raw(GitRepo *r, StrView name, GitOid *oid, Str *symref);
bool git_repo_resolve(GitRepo *r, StrView name, GitOid *out, Str *final_ref);
bool git_repo_ref_exists(GitRepo *r, StrView name);
// HEAD's symbolic target ("refs/heads/main"), or "" when detached (replaces `out`).
void git_repo_head_ref(GitRepo *r, Str *out);
void git_repo_list_refs(GitRepo *r, StrView prefix, GitRefEntries *out);  // replaces
bool git_repo_update_ref(GitRepo *r, StrView name, const GitOid *new_oid, StrView msg, Str *err,
                         const GitOid *expected_old, bool force_reflog);
bool git_repo_set_symbolic_ref(GitRepo *r, StrView name, StrView target, StrView msg, Str *err);
bool git_repo_delete_ref(GitRepo *r, StrView name, Str *err);
void git_repo_read_reflog(GitRepo *r, StrView name, GitReflogEntries *out);  // replaces
bool git_repo_write_reflog(GitRepo *r, StrView name, const GitReflogEntries *entries);
void git_repo_append_reflog(GitRepo *r, StrView name, const GitOid *old_oid, const GitOid *new_oid, StrView msg,
                            bool force);
Str git_repo_ref_file(const GitRepo *r, StrView name);
Str git_repo_log_file(const GitRepo *r, StrView name);
// git's "shorten_unambiguous_ref" (what %(refname:short) prints); replaces `out`.
void git_repo_shorten_ref(GitRepo *r, StrView full, Str *out);
// DWIM a short name ("main", "origin/main", "v1") to a full ref name ("" if none); replaces `out`.
void git_repo_dwim_ref(GitRepo *r, StrView name, Str *out);

// Revisions: names, hex (full or abbreviated), ~N, ^N, ^{tree}, ^{commit},
// @{N} reflog entries (stash@{1}), rev:path, :path, :N:path.
bool git_repo_rev_parse(GitRepo *r, StrView spec, GitOid *out, Str *err);
// The (mode) of `rev:path`, when the spec named a path (mode may be NULL).
bool git_repo_rev_parse_mode(GitRepo *r, StrView spec, GitOid *out, uint32_t *mode, Str *err);

// Identity for a new commit (GIT_{AUTHOR,COMMITTER}_{NAME,EMAIL,DATE},
// user.name/email, author.*/committer.*), time "now" unless the env says.
bool git_repo_ident(const GitRepo *r, bool committer, GitSignature *out, Str *err);

// Upstream of a local branch (full ref), or "" if none (replaces `out`).
void git_repo_upstream_of(GitRepo *r, StrView branch_ref, Str *out);
// Commits reachable from a but not b, and vice versa.
bool git_repo_ahead_behind(GitRepo *r, const GitOid *a, const GitOid *b, int *ahead, int *behind);
bool git_repo_is_ancestor(GitRepo *r, const GitOid *ancestor, const GitOid *descendant);

// ---------------------------------------------------------------- index

typedef struct GitIndexEntry {
    uint32_t ctime_s, ctime_ns, mtime_s, mtime_ns;
    uint32_t dev, ino, mode, uid, gid, size;
    GitOid oid;
    uint16_t flags;      // assume-valid, extended, stage (name length is recomputed on write)
    uint16_t flags_ext;  // skip-worktree, intent-to-add (v3+)
    Str path;
} GitIndexEntry;
int git_index_entry_stage(const GitIndexEntry *e);
void git_index_entry_set_stage(GitIndexEntry *e, int s);
bool git_index_entry_intent_to_add(const GitIndexEntry *e);
bool git_index_entry_skip_worktree(const GitIndexEntry *e);
bool git_index_entry_assume_valid(const GitIndexEntry *e);
void git_index_entry_copy(GitIndexEntry *dst, const GitIndexEntry *src);

typedef struct GitIndex {
    GitIndexEntry *items;  // sorted by (path, stage)
    size_t len, cap;
    uint32_t version;
    int64_t file_mtime_s, file_mtime_ns;  // of the loaded file, for the racy-git check
    bool loaded_from_file;
} GitIndex;
void git_index_init(GitIndex *idx);
void git_index_free(GitIndex *idx);
// Missing file = empty index (success).
bool git_index_load(GitIndex *idx, const char *path, Str *err);
// Writes atomically via `<path>.lock`. Fails if the lock exists.
bool git_index_save(GitIndex *idx, const char *path, Str *err);
// Index of the entry (path, stage), or -1.
long git_index_find(const GitIndex *idx, StrView path, int stage);
// First entry with path >= `path` (any stage).
size_t git_index_lower_bound(const GitIndex *idx, StrView path);
// Inserts or replaces the stage-0 entry (taking `e`), dropping any conflict stages.
void git_index_put(GitIndex *idx, GitIndexEntry *e);
// Removes every stage of `path`. Returns whether anything was removed.
bool git_index_remove(GitIndex *idx, StrView path);
bool git_index_has_conflicts(const GitIndex *idx);

// Lstat-derived fields, in the index's own (truncated 32-bit) units.
typedef struct GitFileStat {
    bool exists;
    bool is_dir, is_reg, is_link;
    bool exec;
    uint32_t ctime_s, ctime_ns, mtime_s, mtime_ns, dev, ino, uid, gid, size;
    uint64_t full_size;
} GitFileStat;
bool git_lstat(const char *path, GitFileStat *st);
// The git mode a file would get in the index (100644/100755/120000).
uint32_t git_mode_from_stat(const GitFileStat *st, const GitConfig *cfg, uint32_t existing_mode);
void git_fill_stat(GitIndexEntry *e, const GitFileStat *st);
// True when the cached stat data says the file is unchanged (git's
// ie_match_stat, minus the content check).
bool git_stat_matches(const GitIndexEntry *e, const GitFileStat *st, const GitConfig *cfg);
// Hashes the worktree file as a blob (symlink -> its target); `content` may be NULL.
bool git_hash_worktree_file(const char *abs, const GitFileStat *st, GitOid *out, Str *content);
bool git_read_worktree_file(const char *abs, const GitFileStat *st, Str *out);

// Builds trees for the index's stage-0 entries and writes any that are
// missing. Fails on unmerged entries.
bool git_write_tree_from_index(GitRepo *repo, const GitIndex *idx, GitOid *out, Str *err);

// ---------------------------------------------------------------- ignore

typedef struct GitIgnoreMatcher GitIgnoreMatcher;
GitIgnoreMatcher *git_ignore_new(GitRepo *repo);
void git_ignore_free(GitIgnoreMatcher *m);
// `rel` is the worktree-relative path ('/'-separated, no trailing '/').
// Loads .gitignore files of every parent directory lazily.
bool git_ignore_is_ignored(GitIgnoreMatcher *m, StrView rel, bool is_dir);

// ---------------------------------------------------------------- status

typedef struct GitStatusEntry {
    char x, y;
    Str path;       // new path for a rename
    Str orig_path;  // rename source
    int score;      // rename similarity (percent)
    uint32_t mode_head, mode_index, mode_wt;
    GitOid oid_head, oid_index;
    bool submodule;
    Str sub_state;              // "N..." by default
    uint32_t stage_mode[4];     // unmerged: modes/ids of stages 1-3
    GitOid stage_oid[4];
} GitStatusEntry;
void git_status_entry_init(GitStatusEntry *e);
void git_status_entry_free(GitStatusEntry *e);

typedef enum GitUntracked { GIT_UNTRACKED_NO, GIT_UNTRACKED_NORMAL, GIT_UNTRACKED_ALL } GitUntracked;
typedef struct GitStatusOptions {
    GitUntracked untracked;
    bool untracked_set;  // false: take status.showUntrackedFiles
    bool ignored;
    bool renames;
    bool ahead_behind;  // count ahead/behind the upstream (a history walk)
    StrList pathspec;   // worktree-relative prefixes
} GitStatusOptions;
void git_status_options_init(GitStatusOptions *o);  // untracked Normal, renames and ahead_behind on
void git_status_options_free(GitStatusOptions *o);

typedef struct GitBranchInfo {
    bool detached, unborn;
    Str head_ref;  // refs/heads/x
    Str branch;    // x
    GitOid head;
    Str upstream;  // short name, e.g. origin/main
    bool has_upstream, gone;
    int ahead, behind;
} GitBranchInfo;
void git_branch_info_init(GitBranchInfo *b);
void git_branch_info_free(GitBranchInfo *b);

typedef struct GitStatusEntries {
    GitStatusEntry *items;
    size_t len, cap;
} GitStatusEntries;

typedef struct GitStatusResult {
    GitStatusEntries changes;  // sorted by path
    StrList untracked, ignored;
    GitBranchInfo branch;
} GitStatusResult;
void git_status_result_init(GitStatusResult *r);
void git_status_result_free(GitStatusResult *r);

bool git_get_branch_info(GitRepo *repo, GitBranchInfo *out, bool with_ab);
bool git_status(GitRepo *repo, const GitStatusOptions *opts, GitStatusResult *out, Str *err, const GitCancel *cancel);
// Untracked (and with `want_ignored`, ignored) paths, git's own collapsing
// of wholly-untracked directories into "dir/" unless `all`. Appends.
void git_list_untracked(GitRepo *repo, const GitIndex *idx, bool all, bool want_ignored, const StrList *pathspec,
                        StrList *untracked, StrList *ignored, const GitCancel *cancel);
bool git_pathspec_match(const StrList *pathspec, StrView path, bool is_dir);

// ---------------------------------------------------------------- diff

typedef struct GitDiffSide {
    Str path;
    uint32_t mode;  // 0: absent
    GitOid oid;     // null for a worktree file not hashed yet
    Str abs;        // set when the content lives in the worktree
    bool loaded;
    Str data;
    bool dirty;  // a submodule with local changes ("Subproject commit X-dirty")
} GitDiffSide;

typedef struct GitDiffPair {
    char status;  // A D M R T
    GitDiffSide a, b;
    int score;      // rename similarity, percent
    Str sub_state;  // porcelain v2 "S<c><m><u>" for a submodule
} GitDiffPair;
typedef struct GitDiffPairs {
    GitDiffPair *items;
    size_t len, cap;
} GitDiffPairs;
void git_diff_side_free(GitDiffSide *s);
void git_diff_pair_init(GitDiffPair *p);  // status 'M'
void git_diff_pair_free(GitDiffPair *p);
void git_diff_pairs_free(GitDiffPairs *p);

// Pairs of changed paths between two flattened trees (path-sorted maps). Appends.
void git_diff_maps(const GitTreeEntries *a, const GitTreeEntries *b, GitDiffPairs *out);
bool git_diff_trees(GitRepo *repo, const GitOid *a, const GitOid *b, const StrList *pathspec, GitDiffPairs *out);
// HEAD-tree (or `tree`) vs index (git diff --cached).
bool git_diff_tree_index(GitRepo *repo, const GitOid *tree, const GitIndex *idx, const StrList *pathspec,
                         GitDiffPairs *out);
// Index vs worktree (git diff).
bool git_diff_index_worktree(GitRepo *repo, const GitIndex *idx, const StrList *pathspec, GitDiffPairs *out);
void git_detect_renames(GitRepo *repo, GitDiffPairs *pairs, int min_score_percent);
bool git_load_side(GitRepo *repo, GitDiffSide *s);

typedef struct GitDiffOptions {
    int context;
    bool patch;
    bool stat;
    int stat_width;
} GitDiffOptions;
void git_diff_options_init(GitDiffOptions *o);  // context 3, patch, width 80
void git_format_patch(GitRepo *repo, GitDiffPairs *pairs, const GitDiffOptions *opts, Str *out);  // appends
// git's dense combined diff (`diff --cc`) of a merge commit against all of
// its parents. `num_paths` receives how many paths differ from every parent.
void git_format_combined(GitRepo *repo, const GitCommit *merge, int *num_paths, Str *out);  // appends
void git_format_stat(GitRepo *repo, GitDiffPairs *pairs, const GitDiffOptions *opts, Str *out);  // appends

// Line diff: hunks of (old_start, old_count, new_start, new_count), 0-based
// starts, git's xdiff conventions after compaction.
typedef struct GitLineHunk {
    long a0, a_len, b0, b_len;
} GitLineHunk;
typedef struct GitLineHunks {
    GitLineHunk *items;
    size_t len, cap;
} GitLineHunks;
typedef struct GitLines {
    StrView *items;
    size_t len, cap;
} GitLines;
void git_diff_lines(const StrView *a, size_t na, const StrView *b, size_t nb, GitLineHunks *out);  // replaces
void git_split_lines(StrView s, GitLines *out);  // replaces; keeps '\n'
bool git_is_binary(StrView s);

// ---------------------------------------------------------------- dates

void git_format_date_short(Str *out, int64_t t, int tz);    // appends
void git_format_date_normal(Str *out, int64_t t, int tz);   // "Thu Oct 15 12:00:00 2026 -0700"
void git_format_date_relative(Str *out, int64_t t, int64_t now);
void git_format_date_iso(Str *out, int64_t t, int tz);
bool git_parse_date(StrView s, int64_t *t, int *tz);

// ---------------------------------------------------------------- commands

// Runs a git command line (argv[0] may be "git") in `cwd`, writing what the
// real git would print to `out` / `err` (appended) and returning its exit
// code. Commands outside the in-house subset return -2 without doing
// anything (git_is_supported answers that up front); network commands are
// never in-house. Non-fast-forward `merge`, `rebase`, and a `stash apply`
// that needs a real three-way content merge run the git CLI from here (on
// the calling thread).
int git_run_command(const StrView *argv, size_t argc, const char *cwd, Str *out, Str *err, const GitCancel *cancel);
bool git_is_supported(const StrView *argv, size_t argc);
// Blocking subprocess helper (hooks, the CLI fallbacks above). `env` holds
// n_env name/value pairs; `out`/`err` (appended) and `stdin_data` may be NULL.
int git_run_process(const StrView *argv, size_t argc, const char *cwd, const StrView *env, size_t n_env, Str *out,
                    Str *err, const StrView *stdin_data);

// Replaces the index's copy of `rel` with `content` (hunk staging).
bool git_stage_content(GitRepo *repo, StrView rel, StrView content, Str *err);

#endif
