#ifndef MEP_TEXT_DIFF_H
#define MEP_TEXT_DIFF_H

// Myers diff (NVIM_PARITY_PLAN.md Part IV Phase 17): the equivalent of
// Neovim's built-in vim.diff(), needed so git-gutter hunks don't have to
// shell `git diff` per keystroke. A small, dependency-free module (not
// part of the editor, where this originated) specifically so it can be
// shared by things that don't want the editor's own large dependency
// footprint -- CRDT_PERFORMANCE_PLAN.md Phase 3 reuses it from
// collab_session.c for a multi-hunk local-edit diff, which needs to
// stay linkable without pulling in the whole editor (mep-collab-session-
// test, in particular, builds collab_session.c with no editor at
// all). Its other callers are ed_git_gutter_refresh/ed_git_stage_hunk and
// mep.diff_lines.
//
// (It was briefly a C++20 module; C_MIGRATION_PLAN.md Stage 0 made it a
// header again.)

#include <stddef.h>

#include "base/str.h"

typedef struct TextDiffHunk {
    int old_start, old_count, new_start, new_count;
} TextDiffHunk;

/** @brief A list of hunks (same layout as ARRAY(TextDiffHunk)); free `items` when done. */
typedef struct TextDiffHunks {
    TextDiffHunk *items;
    size_t len, cap;
} TextDiffHunks;

// Classic O(ND) Myers diff (Myers 1986), operating on opaque line indices
// via equality only -- returns the *edit script* as a sequence of (line
// present only in `a`) / (line present only in `b`) markers, coalesced
// into contiguous hunks. old_start/new_start are 1-indexed (gitsigns
// convention: a pure insertion is reported at the line after which it
// was inserted, 0 if at the very top).
//
// The D in O(ND) is the edit distance, and the backtracking trace this
// keeps costs O(D^2) memory, so an input whose two sides have almost
// nothing in common is quadratic in the size of the input itself. That
// is not hypothetical: a 15MB PDF handed to this against an empty
// buffer wanted ~35GB of trace and took half a minute (see
// ed_buffer_has_file_text, which is the other half of that fix).
// TEXT_DIFF_MAX_EDIT_DISTANCE bounds it: a diff that needs more edits than that is
// not something a reader -- or a sign column -- gets anything out of, so
// it degrades to the one honest answer available cheaply, "all of `a`
// became all of `b`", as a single whole-file hunk. Real editing never
// comes near it (a one-line change has D == 2 whatever the file size).
#define TEXT_DIFF_MAX_EDIT_DISTANCE 2000

/**
 * @brief Computes the Myers O(ND) diff between line sequences `a` (n lines, the "old" side) and `b`
 * (m lines, the "new" side), coalesced into contiguous hunks appended to `out` -- or one whole-file hunk
 * if the edit distance exceeds TEXT_DIFF_MAX_EDIT_DISTANCE.
 */
void text_diff_myers(const StrView *a, size_t n, const StrView *b, size_t m, TextDiffHunks *out);

#endif  // MEP_TEXT_DIFF_H
