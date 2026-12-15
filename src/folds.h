#ifndef MEP_FOLDS_H
#define MEP_FOLDS_H

// Fold ranges and the one piece of fold logic with no editor state in it
// (NVIM_PARITY_PLAN.md Part I Phase 5). Split out of editor.h so it can be
// unit-tested windowlessly (mep-fold-test) -- the invariants below are what
// stand between a fold set and the "it broke and I can't open it" symptoms
// described on NormalizeFoldList, and those are worth covering without a
// GL context and a real window in the way.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "line_edit.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
extern "C" {
#endif

// A fold range. `provider` is a free-form tag (e.g. "manual", "org",
// "markdown", "treesitter") so a provider can find-and-replace just its
// own folds without disturbing another's.
typedef struct FoldSpan {
    int start_row;
    int end_row;  // inclusive
    bool closed;
#ifdef __cplusplus
    mep_cxx::StrField provider;

    FoldSpan(int start = 0, int end = 0, bool is_closed = true, std::string_view tag = "manual")
        : start_row(start), end_row(end), closed(is_closed), provider{} {
        provider = tag;
    }
    FoldSpan(const FoldSpan &other)
        : FoldSpan(other.start_row, other.end_row, other.closed, other.provider.view()) {}
    FoldSpan(FoldSpan &&other) noexcept
        : start_row(other.start_row), end_row(other.end_row), closed(other.closed), provider{} {
        *provider.c() = std::exchange(*other.provider.c(), Str{});
    }
    FoldSpan &operator=(const FoldSpan &other) {
        start_row = other.start_row;
        end_row = other.end_row;
        closed = other.closed;
        provider = other.provider;
        return *this;
    }
    FoldSpan &operator=(FoldSpan &&other) noexcept {
        if (this != &other) {
            start_row = other.start_row;
            end_row = other.end_row;
            closed = other.closed;
            str_free(provider.c());
            *provider.c() = std::exchange(*other.provider.c(), Str{});
        }
        return *this;
    }
    ~FoldSpan() { str_free(provider.c()); }
#else
    Str provider;
#endif
} FoldSpan;

/** @brief A list of folds (same layout as ARRAY(FoldSpan)); folds_list_free frees each provider too. */
typedef struct FoldList {
    FoldSpan *items;
    size_t len, cap;
} FoldList;

void folds_list_free(FoldList *l);
/** @brief Appends a fold (copying `provider`). */
void folds_list_push(FoldList *l, int start_row, int end_row, bool closed, StrView provider);

/**
 * @brief Restores a fold list to the invariants every fold consumer assumes.
 * @param folds The list to repair, in place.
 * @param line_count The buffer's current line count; ranges are clamped into it.
 *
 * Three invariants, and a fold set violating any one of them reads to the
 * user as "the fold broke and I can't open it":
 *
 * 1. Every range lies inside the file. A stale end_row past EOF makes
 *    DrawPane skip the whole rest of the buffer (it jumps the row cursor
 *    to end_row, which then fails the loop bound), so the text below the
 *    fold is simply gone with no summary row to click. Plenty of buffer
 *    mutations never route through Editor::ShiftFoldsForLineEdit --
 *    undo/redo swap the whole line vector, :e! re-reads the file,
 *    mep.buf_set_lines replaces it from Lua, a collaborator's edit lands
 *    in a buffer that isn't active -- so this is not a theoretical case.
 * 2. No two folds share a range. `zf` over the same lines twice used to
 *    stack two identical folds, and since za/zo open exactly one level
 *    per press, the copy underneath kept the rows hidden -- the fold
 *    looked like it refused to open.
 * 3. Folds nest, never cross. DrawPane only collapses a fold at its
 *    *start* row and then skips to its end, so given [10,50] and [20,60]
 *    it draws the first, jumps to 51, and never reaches row 20 -- yet
 *    the cursor logic still calls rows 51-60 hidden. The result is rows
 *    that render as ordinary text but refuse the cursor, belonging to a
 *    fold with no summary line anywhere to open it from. A crossing pair
 *    is merged by widening the earlier fold to cover the later one,
 *    which nests them without losing either range (clipping the inner
 *    one instead can erase a fold the user made by hand).
 *
 * On return the list is sorted by start row ascending, then end row
 * descending -- outer before inner. That ordering is canonical, which is
 * what lets Editor::LayoutFingerprint hash the list directly: a provider
 * rebuilding the same ranges in a different order must not read as a
 * change worth writing a session file for.
 */
void folds_normalize(FoldList *folds, int line_count);

/**
 * @brief Moves every fold boundary to account for lines inserted or removed at `at_row`.
 * @param folds The list to shift, in place.
 * @param at_row The row lines were inserted at / removed from.
 * @param count Lines inserted (positive) or removed (negative).
 * @param line_count The buffer's line count *after* the edit.
 *
 * Applied independently to start_row and end_row, so a range grows or
 * shrinks correctly when the edit lands inside it rather than before it
 * -- inserting a line inside an open block extends end_row without
 * moving start_row, while inserting above the block moves both. A
 * start_row strictly inside a deleted run collapses to `at_row`; an
 * end_row stops at `at_row - 1`, since `at_row` itself is the first line
 * *after* the deleted run and so outside the fold.
 */
void folds_shift(FoldList *folds, int at_row, int count, int line_count);

/**
 * @brief The text a fold was made over: its first and last line, verbatim.
 *
 * A row number is only meaningful against one particular version of a
 * file, and a fold outlives that version -- it is written to a session
 * file, read back a day later, and in between the file may have been
 * edited by another editor, a formatter, an AI agent in a terminal pane
 * or a `git pull`. Rows alone cannot survive any of that: the fold comes
 * back sitting four lines above its own function, which is the whole of
 * the "I open a file with folds in it and everything is offset" report.
 *
 * The two lines are what lets the fold be *found* again instead
 * (folds_refind_by_anchor), so it either lands back on its own text or is
 * dropped -- never left pointing at somebody else's.
 */
typedef struct FoldAnchorC {
    Str head;    // the fold's start row as it read when the fold was made
    Str tail;    // its end row
    Str before;
    Str after;
} FoldAnchorC;

void fold_anchor_free(FoldAnchorC *a);

/**
 * @brief Whether a line says enough about itself to find it by.
 * @param line The line to judge.
 * @return true when it has any non-whitespace content.
 *
 * A blank line (or one of pure indentation) matches hundreds of places in
 * a Python file, so matching one proves nothing -- those are the lines
 * the callers below fall back to arithmetic for.
 */
bool fold_anchor_usable(StrView line);

/**
 * @brief Finds the rows a fold's own text occupies in a (possibly changed) line vector.
 * @param anchor The text the fold was made over.
 * @param want_start The row it used to start on -- the search's centre, since most edits move a fold a little, not a lot.
 * @param want_span end_row - start_row as it used to be; likewise the preferred distance between the two matches.
 * @param lines The text to search.
 * @param start Receives the new start row.
 * @param end Receives the new end row.
 * @return true if the fold's text was found (and `start`/`end` written), false if it is gone.
 *
 * Both the fold's own lines have to match, which already pins the range
 * down where either half alone would be ambiguous. Candidates are then
 * ranked by, in order:
 *
 * 1. How much of the surrounding context (FoldAnchor::before/after) still
 *    matches. This outranks proximity because it is the only thing that
 *    separates genuinely identical folds -- twelve classes with the same
 *    `__init__` body differ *only* in the `class Thing7:` line above, so
 *    a fold five rows from where it was but under the wrong class is the
 *    wrong answer, and the one thirty rows away under the right one is
 *    not. Blank context counts neither for nor against: a blank line
 *    above a `def` says nothing about which `def` it is.
 * 2. Proximity to where the fold already was. Most edits move a fold a
 *    little, not across the file -- and without this an insert of ten
 *    lines could hand the fold to an identical function five hundred
 *    rows further down.
 * 3. Fidelity to its old span, which is how a line added inside the fold
 *    (its end moved down by one, still the same fold) is preferred over
 *    some far-off repeat of the same last line.
 *
 * A blank end line is the one concession: `zf` over a trailing blank row
 * leaves an anchor that cannot be matched, so a matched head plus the old
 * span is accepted there. A blank *start* line is not anchorable at all
 * and the caller is told so (false), to fall back on whatever arithmetic
 * it has.
 */
bool folds_refind_by_anchor(const FoldAnchorC *anchor, int want_start, int want_span, const StrView *lines,
                            size_t nlines, int *start, int *end, int window_lo, int window_hi);

/**
 * @brief Reads a fold's anchor -- its own two lines plus the context either side -- out of a line vector.
 * @param lines The text the fold's rows are true of.
 * @param start_row The fold's start row.
 * @param end_row Its (inclusive) end row.
 * @return The anchor; empty if the rows aren't inside `lines`.
 *
 * One definition, used by everything that records an anchor (the session
 * save, the buffer-swap shift), so a fold is always looked for by the
 * same text it was filed under.
 */
FoldAnchorC fold_anchor_for(const StrView *lines, size_t nlines, int start_row, int end_row);

/**
 * @brief The outermost closed fold hiding a row, if any.
 * @param folds The fold list to consult.
 * @param row The row in question.
 * @param fold_start_row Receives the row the hidden row actually displays on (the fold's summary line).
 * @return true when `row` is inside a closed fold rather than being one's start row.
 *
 * The *outermost* one, not whichever the vector lists first: with nesting
 * they differ, and only the outermost fold's start row is itself on
 * screen, so reporting an inner one hands the caller a row no more
 * visible than the one it asked about. Editor::IsRowHiddenByFold answers
 * for the active buffer through this; the pane fixups need it for a
 * buffer that isn't active.
 */
bool folds_row_hidden(const FoldSpan *folds, size_t nfolds, int row, int *fold_start_row);

/**
 * @brief One fold's re-found position, or the news that its text is gone.
 */
typedef struct RefoundFoldC {
    bool found;
    int start_row;
    int end_row;
} RefoundFoldC;

/**
 * @brief Re-finds a whole fold list by its anchors, keeping folds that were nested nested.
 * @param folds The folds as they were before the text changed.
 * @param anchors One anchor per fold, taken from that same text (fold_anchors_for).
 * @param lines The text to find them in.
 * @return One result per input fold, in the input's order.
 *
 * Folds cannot be re-found one at a time and then simply collected: each
 * lookup is independent, so an inner fold whose own last line was
 * rewritten can match a copy of that line *below* its parent and come
 * back as a range that starts inside the parent and ends after it. That
 * is a crossing pair, and folds_normalize resolves crossings by
 * widening the outer fold -- so the class the user folded silently grows
 * to cover whatever followed it. "The fold swallowed lines I never
 * selected", arrived at from a new direction.
 *
 * Nesting is known *before* the edit, though, and it is information worth
 * keeping: a fold that was inside another one is still inside it
 * afterwards or it is gone. So parents are resolved first and each child
 * is then looked for only within its parent's new range. A child with
 * nowhere to be found inside its parent is reported missing, which leaves
 * the caller to drop it (or fall back to arithmetic) rather than to place
 * it somewhere it cannot belong.
 */
/* Returns nfolds entries (malloc'd; caller frees). */
RefoundFoldC *folds_refind_by_anchors(const FoldSpan *folds, size_t nfolds, const FoldAnchorC *anchors, size_t nanchors,
                                      const StrView *lines, size_t nlines);

/**
 * @brief Moves folds across a replaced run of lines, preferring each fold's own text to arithmetic.
 * @param folds The list to move, in place.
 * @param anchors One anchor per fold, taken before the edit (fold_anchors_for).
 * @param at_row The first row of the replaced run.
 * @param removed How many lines the run had.
 * @param inserted How many lines replaced them.
 * @param lines The buffer's lines *after* the replacement.
 *
 * The arithmetic -- the delete, then the insert, the same two steps
 * folds_shift does -- is right whenever the replacement leaves a fold's
 * text where the row maths says it is, and it is all there is to go on
 * when a fold's own lines were part of what got rewritten. What it cannot
 * do is survive a replacement that *covers* a fold: `:Format` rewrites
 * the whole file as one replace, so every fold in it was deleted and
 * nothing the arithmetic produced came back -- which is the other half of
 * "I have to delete all my folds and make them again".
 *
 * So each fold is first looked for by its own text, exactly as a session
 * restore looks for it, and only falls back to the arithmetic when that
 * text is gone.
 */
void folds_shift_for_replace(FoldList *folds, const FoldAnchorC *anchors, size_t nanchors, int at_row, int removed,
                             int inserted, const StrView *lines, size_t nlines);

/**
 * @brief Shifts folds after a buffer's whole line vector was swapped for another.
 * @param folds The list to shift, in place.
 * @param before The line vector that was replaced.
 * @param after The line vector now in the buffer.
 *
 * Undo and redo don't present as an (at_row, count) edit -- they replace
 * the text outright -- so each fold's own first and last line are looked
 * for in the new text (folds_refind_by_anchor) and the fold moves to where
 * they are now. That handles the scattered, many-places-at-once rewrite a
 * `:e!` of a reformatted file is, which no single (at_row, count) can
 * describe at all.
 *
 * A fold whose text can't be found that way -- a blank start line, or an
 * undo that rewrote the very line the fold starts on -- falls back to the
 * older rule: everything above the first row the two versions disagree on
 * is untouched, so treat the line-count difference as an insert or delete
 * there. For the contiguous insert or delete an undo almost always is,
 * that is exactly the edit that was undone, run backwards.
 *
 * This is the "folds became offset" bug: deleting four lines shifted the
 * folds up correctly, and undoing it put the four lines back without
 * putting the folds back, so every fold below the deletion sat four rows
 * above its own text from then on -- and the drift compounded with each
 * further undo until the fold set was worth nothing but deleting.
 */
void folds_shift_for_text_swap(FoldList *folds, const StrView *before, size_t nbefore, const StrView *after,
                               size_t nafter);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The editor still stores std::vector<Fold> per buffer. Read-only
// queries borrow those records, and mutators use an owning C FoldList.
#include <algorithm>
#include <span>
#include <cstdlib>
#include <string>
#include <tuple>
#include <vector>

#include "base/cxx_shim.h"

using Fold = FoldSpan;

struct FoldAnchor {
    std::string head;  // the fold's start row as it read when the fold was made
    std::string tail;  // its end row
    // The lines immediately outside it, which is what tells two identical
    // folds apart. Real Python repeats itself exactly -- a dozen classes
    // whose `    def __init__(self):` ... `        return None` are
    // byte-for-byte the same -- and for those the only distinguishing text
    // is the `class Thing7:` directly above. Empty when the fold sat at
    // the very top or bottom of the file, or when an older session file
    // recorded no context at all.
    std::string before;
    std::string after;
};

struct AnchoredFold {
    Fold fold;
    FoldAnchor anchor;
};

struct RefoundFold {
    bool found = false;
    int start_row = 0;
    int end_row = 0;
};

namespace folds_shim {
inline FoldList ToC(const std::vector<Fold> &folds) {
    FoldList l = {nullptr, 0, 0};
    for (const Fold &f : folds) folds_list_push(&l, f.start_row, f.end_row, f.closed, str_view(f.provider.c()));
    return l;
}
inline void FromC(FoldList &l, std::vector<Fold> &folds) {
    folds.clear();
    folds.reserve(l.len);
    for (size_t i = 0; i < l.len; i++) folds.push_back(std::move(l.items[i]));
    folds_list_free(&l);
}
inline FoldAnchorC AnchorToC(const FoldAnchor &a) {
    return FoldAnchorC{str_from(mepc::sv(a.head)), str_from(mepc::sv(a.tail)), str_from(mepc::sv(a.before)),
                       str_from(mepc::sv(a.after))};
}
inline FoldAnchor AnchorFromC(FoldAnchorC &c) {
    FoldAnchor a;
    a.head = mepc::to_std(c.head);
    a.tail = mepc::to_std(c.tail);
    a.before = mepc::to_std(c.before);
    a.after = mepc::to_std(c.after);
    fold_anchor_free(&c);
    return a;
}
struct Anchors {
    std::vector<FoldAnchorC> v;
    explicit Anchors(const std::vector<FoldAnchor> &anchors) {
        for (const FoldAnchor &a : anchors) v.push_back(AnchorToC(a));
    }
    ~Anchors() {
        for (FoldAnchorC &a : v) fold_anchor_free(&a);
    }
    Anchors(const Anchors &) = delete;
    Anchors &operator=(const Anchors &) = delete;
};
}  // namespace folds_shim

inline void NormalizeFoldList(std::vector<Fold> &folds, int line_count) {
    FoldList l = folds_shim::ToC(folds);
    folds_normalize(&l, line_count);
    folds_shim::FromC(l, folds);
}
inline void ShiftFoldList(std::vector<Fold> &folds, int at_row, int count, int line_count) {
    FoldList l = folds_shim::ToC(folds);
    folds_shift(&l, at_row, count, line_count);
    folds_shim::FromC(l, folds);
}
inline bool FoldAnchorUsable(const std::string &line) { return fold_anchor_usable(mepc::sv(line)); }
inline bool RefindFoldByAnchor(const FoldAnchor &anchor, int want_start, int want_span,
                               const std::vector<std::string> &lines, int *start, int *end, int window_lo = 0,
                               int window_hi = -1) {
    FoldAnchorC a = folds_shim::AnchorToC(anchor);
    const std::vector<StrView> v = mepc::views(lines);
    const bool found = folds_refind_by_anchor(&a, want_start, want_span, v.data(), v.size(), start, end, window_lo, window_hi);
    fold_anchor_free(&a);
    return found;
}
inline FoldAnchor FoldAnchorFor(const std::vector<std::string> &lines, int start_row, int end_row) {
    const std::vector<StrView> v = mepc::views(lines);
    FoldAnchorC c = fold_anchor_for(v.data(), v.size(), start_row, end_row);
    return folds_shim::AnchorFromC(c);
}
inline FoldAnchor FoldAnchorFor(const StrList &lines, int start_row, int end_row) {
    const auto views = mepc::views(lines);
    FoldAnchorC anchor = fold_anchor_for(views.data(), views.size(), start_row, end_row);
    return folds_shim::AnchorFromC(anchor);
}
inline std::vector<FoldAnchor> FoldAnchorsFor(std::span<const Fold> folds, const StrList &lines) {
    const auto views = mepc::views(lines);
    std::vector<FoldAnchor> out;
    out.reserve(folds.size());
    for (const Fold &fold : folds) {
        FoldAnchorC anchor = fold_anchor_for(views.data(), views.size(), fold.start_row, fold.end_row);
        out.push_back(folds_shim::AnchorFromC(anchor));
    }
    return out;
}
inline bool RowHiddenByFoldIn(const std::vector<Fold> &folds, int row, int *fold_start_row) {
    return folds_row_hidden(folds.data(), folds.size(), row, fold_start_row);
}
template <class Lines = std::vector<std::string>>
inline std::vector<RefoundFold> RefindFoldsByAnchors(const std::vector<Fold> &folds,
                                                     const std::vector<FoldAnchor> &anchors,
                                                     const Lines &lines) {
    folds_shim::Anchors a(anchors);
    const std::vector<StrView> v = mepc::views(lines);
    RefoundFoldC *r = folds_refind_by_anchors(folds.data(), folds.size(), a.v.data(), a.v.size(), v.data(), v.size());
    std::vector<RefoundFold> out(folds.size());
    for (size_t i = 0; i < folds.size(); i++) out[i] = RefoundFold{r[i].found, r[i].start_row, r[i].end_row};
    std::free(r);
    return out;
}
inline std::vector<FoldAnchor> FoldAnchorsFor(const std::vector<Fold> &folds, const std::vector<std::string> &lines) {
    std::vector<FoldAnchor> out;
    out.reserve(folds.size());
    for (const Fold &f : folds) out.push_back(FoldAnchorFor(lines, f.start_row, f.end_row));
    return out;
}
inline void ShiftFoldListForReplace(std::vector<Fold> &folds, const std::vector<FoldAnchor> &anchors, int at_row,
                                    int removed, int inserted, const std::vector<std::string> &lines) {
    FoldList l = folds_shim::ToC(folds);
    folds_shim::Anchors a(anchors);
    const std::vector<StrView> v = mepc::views(lines);
    folds_shift_for_replace(&l, a.v.data(), a.v.size(), at_row, removed, inserted, v.data(), v.size());
    folds_shim::FromC(l, folds);
}
inline void ShiftFoldListForTextSwap(std::vector<Fold> &folds, const std::vector<std::string> &before,
                                     const std::vector<std::string> &after) {
    FoldList l = folds_shim::ToC(folds);
    const std::vector<StrView> vb = mepc::views(before), va = mepc::views(after);
    folds_shift_for_text_swap(&l, vb.data(), vb.size(), va.data(), va.size());
    folds_shim::FromC(l, folds);
}
#endif

#endif  // MEP_FOLDS_H
