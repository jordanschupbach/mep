#ifndef MEP_ORG_DOC_H
#define MEP_ORG_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/defaults.h"
#include "base/map.h"
#include "base/str.h"

// Deliberately raylib-free (same reasoning as sheet_doc.h/pdf_doc.h): the
// outline model and its parsing/rewrite helpers are pure CPU-side data
// structures operating on plain lines (StrView arrays), usable/testable
// without a GL context. main.cpp/editor.cpp own turning this into an
// interactive Kanban board / Gantt chart and splicing rewritten lines back
// into a Buffer's own `lines` (the org file's *actual* text -- there is no
// separate binary model to save, unlike Workbook/OfficeDoc; see the
// Kanban/Gantt plan's "Key architectural decision").
//
// A hand-rolled, intentionally partial org outline reader -- not a general
// org-mode parser. Scope, matching this repo's convention of naming
// exclusions rather than silently omitting them:
//   - Only the first "#+TODO:" line in a file is honored.
//   - A headline's SCHEDULED/DEADLINE must appear together on the single
//     planning line immediately following it (the normal org-export
//     convention); additional planning lines are not scanned.
//   - Timestamp repeaters/warning periods ("+1w", "-2d") and time RANGES
//     ("09:00-10:30") are not modeled -- only the first HH:MM, if any, is
//     read as a time-of-day. The rest of a timestamp's original text is
//     preserved verbatim by every rewrite helper below, which only ever
//     replaces the "YYYY-MM-DD Day" portion of a "<...>" token, never the
//     whole span.
//   - :EFFORT:, :ID:, :BLOCKER:, :ASSIGNEE:/ :TEAM:, and :PROGRESS: are read
//     from an immediately-following :PROPERTIES: drawer. BLOCKER is a
//     whitespace/comma-separated list of predecessor IDs, used by the Gantt
//     view to draw dependency arrows.
//
// Conventions (C_MIGRATION_PLAN.md): a document is `const StrView *lines,
// size_t n`. Every `Str *out` is caller-initialized and overwritten; every
// `StrList *out` / array out-parameter is caller-initialized and appended
// to (pass an empty one). Each struct with owned fields has an _init and a
// _free.

// The outline (OrgDocTimestamp, OrgDocHeadline, OrgDocOutline) is one
// struct for both languages (C_MIGRATION_PLAN.md pattern 2): C++ sees its
// Str / StrList / array fields through base/cxx_fields.h, under the old
// names OrgTimestamp / OrgHeadline / OrgOutline, so a Kanban or Gantt
// session can hold it in C while C++ drawing code reads it as before.
#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_ORG_FIELD(cxx, c) cxx
// C++ special members over the C init/copy/free of a value type.
#define MEP_ORG_VALUE_MEMBERS(T) \
    T();                         \
    T(const T &o);               \
    T(T &&o) noexcept;           \
    T &operator=(const T &o);    \
    T &operator=(T &&o) noexcept; \
    ~T();
// An optional string (OrgDocOptStr) read like std::optional<std::string>.
struct OrgOptStrField {
    bool present;
    mep_cxx::StrField value_;
    bool has_value() const { return present; }
    explicit operator bool() const { return present; }
    const mep_cxx::StrField &operator*() const { return value_; }
    const mep_cxx::StrField *operator->() const { return &value_; }
    std::string value() const { return value_.str(); }
    std::string value_or(const std::string &d) const { return present ? value_.str() : d; }
    OrgOptStrField &operator=(const std::string &s) {
        present = true;
        value_ = s;
        return *this;
    }
    void reset() {
        present = false;
        value_ = "";
    }
};
// OrgDocHeaderArgSpec's kind, as C++ names it (defined with the shim below).
enum class OrgHeaderArgKind;
// OrgLspStatus's state, as C++ names it (defined with the shim below).
enum class OrgLspState;
#define MEP_ORG_ENUM_FIELD(cxx, c) cxx
#else
#define MEP_ORG_ENUM_FIELD(cxx, c) c
#define MEP_ORG_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(int) OrgIntArray;

// A string that may be absent.
typedef struct OrgDocOptStr {
    bool present;
    Str value;
} OrgDocOptStr;

typedef struct OrgDocTimestamp {
    bool present;
    int year, month, day;
    bool has_time;
    int hour, min;
    // Full original "<2026-08-25 Tue +1w>"-style token, kept so rewrite
    // helpers can preserve everything after the weekday verbatim.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) raw;
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocTimestamp)
#endif
} OrgDocTimestamp;

typedef struct OrgDocHeadline {
    int level;              // count of leading '*'
    MEP_ORG_FIELD(mep_cxx::StrField, Str) todo_keyword;  // "" if the headline has none
    bool is_done_keyword;   // classified against the parsed TODO/DONE sequence
    char priority;          // 'A'.. from "[#A]", or 0 if absent
    MEP_ORG_FIELD(mep_cxx::StrField, Str) title;  // after TODO keyword + priority, before tags
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) tags;
    OrgDocTimestamp scheduled, deadline;
    MEP_ORG_FIELD(OrgOptStrField, OrgDocOptStr) effort;  // raw "H:MM" from a :EFFORT: property
    MEP_ORG_FIELD(mep_cxx::StrField, Str) id;             // :ID: property, if any
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) blockers;  // :BLOCKER: predecessor IDs
    MEP_ORG_FIELD(mep_cxx::StrField, Str) assignee;       // :ASSIGNEE: or :TEAM: label
    int progress;           // :PROGRESS: percentage, clamped 0..100

    // Inclusive line-index range in the source `lines` this headline's
    // whole subtree (itself + every deeper-level line until the next
    // sibling-or-shallower headline) occupies. This is what a Kanban card
    // move/delete or a `line_start` retitle actually operates on.
    int line_start, line_end;
    int planning_line;  // index of the SCHEDULED/DEADLINE line, -1 if none
    int parent_index;   // index into OrgDocOutline::headlines, -1 if top-level
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocHeadline)
#endif
} OrgDocHeadline;

typedef ARRAY(OrgDocHeadline) OrgDocHeadlineArray;

typedef struct OrgDocOutline {
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) todo_keywords;  // from the first "#+TODO:" line; default {"TODO"}
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) done_keywords;  // default {"DONE"}
    MEP_ORG_FIELD(mep_cxx::ListField<OrgDocHeadline>, OrgDocHeadlineArray) headlines;  // flattened, document order
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocOutline)
#endif
} OrgDocOutline;

void org_timestamp_init(OrgDocTimestamp *ts);
void org_timestamp_free(OrgDocTimestamp *ts);
/** @brief Replaces `dst` with a deep copy of `src`. */
void org_timestamp_copy(OrgDocTimestamp *dst, const OrgDocTimestamp *src);
void org_headline_init(OrgDocHeadline *h);
void org_headline_free(OrgDocHeadline *h);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void org_headline_copy(OrgDocHeadline *dst, const OrgDocHeadline *src);
void org_outline_init(OrgDocOutline *o);
void org_outline_free(OrgDocOutline *o);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void org_outline_copy(OrgDocOutline *dst, const OrgDocOutline *src);

// --- Display-side scans (Editor::OrgLinkScan / DrawPane, main.cpp) ---
// These answer "what should this line look like", not "what does this file
// mean", but they live here for the same reason everything else in this
// header does: they are pure functions over plain lines, so they can be
// tested without a GL context (org_doc_test.cpp) -- which matters, because
// link syntax is exactly the kind of thing that breaks on the edge cases
// (`[[a]][[b]]` on one line, an empty target, a URL sitting inside a
// bracket link) rather than on the common path.

// Headline depth: the count of leading `*` when they start at column 0 and
// are followed by a space, else 0. Deliberately stricter than "starts with
// a star": `*bold*` opening a line and an indented `  * item` bullet are
// both not headlines.
/**
 * @brief Returns an org headline's depth (count of leading `*`), or 0 when the line isn't a headline.
 * @param line the line to measure
 * @return the headline level (1-based), or 0
 */
int org_headline_level(StrView line);

// A headline's leading stars are markup like any other: what they say
// (this row's depth) the render already says with size and colour
// (kOrgHeadingStyles/OrgHeadlineLevel1..3, editor.h), so concealment
// hides them and indents the title one column per level below the first
// instead -- real org's own org-indent-mode look, and the reason a
// rendered outline reads as a document rather than as a run of asterisks.
//
// Two numbers, one definition, because two renderers have to agree on
// them (DrawPane's row loop and its closed-fold summary, main.cpp):
// org_headline_star_hide_len is what the render drops from the front of the
// line -- the stars *and* the single space separating them from the
// title, so a level-1 headline's title starts at the margin -- and
// org_headline_star_indent_cols is the indent drawn in its place. The
// difference between them is 2 at every depth, which is exactly how far
// left a headline's title slides when its stars are hidden.
/**
 * @brief Returns the bytes at the start of an org headline the render hides (stars plus their separating space), or 0 when the line isn't a headline.
 * @param line the line to measure
 * @return the prefix length to hide, or 0
 */
int org_headline_star_hide_len(StrView line);
/**
 * @brief Returns the columns of indentation the render draws in place of a headline's hidden stars (level - 1), or 0 when the line isn't a headline.
 * @param line the line to measure
 * @return the indent width in columns, or 0
 */
int org_headline_star_indent_cols(StrView line);

// --- Org emphasis marker boundaries -----------------------------------
//
// Org only lets `*bold*`, `/italic/`, `_under_`, `+strike+`, `=verbatim=`
// and `~code~` open after one of a *specific* set of characters and close
// before another (`org-emphasis-regexp-components`' PRE and POST classes,
// reproduced exactly): PRE is start-of-line, whitespace, `-`, `(`, `'`,
// `"` or `{`; POST is end-of-line, whitespace, `-`, `.`, `,`, `:`, `!`,
// `?`, `;`, `'`, `"`, `)`, `}` or `[`.
//
// The looser "any non-alphanumeric will do" rule these scanners used
// before let a marker open after punctuation that org never treats as a
// boundary, and `/` in a URL is the case that bites: in
// `see [[https://example.com][Site]] and https://example.org`, the second
// `/` of the first `//` opened an italic run that closed on the `/` of
// the *second* URL, so a whole stretch of prose (the bracket link's own
// concealed markup included) was drawn as concealed italic text painted
// over the link. Reported live as "funny rendering"; the same class of
// over-match as `$..$` math matching inside a code block.
/**
 * @brief Reports whether a character may immediately precede an opening org emphasis marker.
 * @param c the character before the marker, or '\0' for start-of-line
 * @return true if `c` is in org's PRE class (or is start-of-line)
 */
bool org_emphasis_pre_ok(char c);
/**
 * @brief Reports whether a character may immediately follow a closing org emphasis marker.
 * @param c the character after the marker, or '\0' for end-of-line
 * @return true if `c` is in org's POST class (or is end-of-line)
 */
bool org_emphasis_post_ok(char c);
/**
 * @brief Reports whether a character is org emphasis "border" whitespace, which may not sit just inside a marker pair.
 * @param c the character to test
 * @return true if `c` is a space or tab
 */
bool org_emphasis_border_blank(char c);

// One link found on a line. `col_start`/`col_end` bound the *raw markup*
// (half-open, byte offsets, the same convention Decoration uses);
// `display` is what should be drawn in its place when markup is concealed.
typedef struct OrgDocLinkSpan {
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocLinkSpan)
#endif
    int col_start;
    int col_end;
    MEP_ORG_FIELD(mep_cxx::StrField, Str) target;
    MEP_ORG_FIELD(mep_cxx::StrField, Str) display;
    // True for a `[[...]]` link, whose markup is hidden behind `display`.
    // False for a bare URL, which is already its own display text.
    bool bracketed;
} OrgDocLinkSpan;

typedef ARRAY(OrgDocLinkSpan) OrgDocLinkSpanArray;

void org_link_span_init(OrgDocLinkSpan *s);
void org_link_span_free(OrgDocLinkSpan *s);
void org_link_span_copy(OrgDocLinkSpan *dst, const OrgDocLinkSpan *src);  // dst uninitialized: filled
void org_link_spans_free(OrgDocLinkSpanArray *spans);

// Every `[[target]]` / `[[target][description]]` and every bare
// `http(s)://...` on `line`, in column order. A bare URL that falls inside
// a bracket link's own span is not reported separately -- the bracket link
// already covers it, and two overlapping links on the same columns would
// give the renderer two conflicting things to draw and click.
//
// `display` drops the scheme noise org itself drops from a bare link's
// display: `file:`, `id:`, and a leading `*`/`#`. A link with a
// description always displays that description verbatim.
//
// Text inside a `=verbatim=` or `~code~` run is not scanned at all: org
// treats it as literal, and a help page writing `=[[file:x]]=` to *show*
// link syntax must not end up with a live link there.
//
// Scope, named rather than silently omitted: only the `http`/`https`
// schemes are recognized unbracketed. A bare `www.example.com`, `mailto:`
// or `ftp://` is left as plain text -- inside a bracket link every scheme
// works, and guessing at unbracketed ones turns ordinary prose (a
// sentence ending in a domain name) into a link.
/**
 * @brief Finds every org bracket link and bare http(s) URL on a line, in column order.
 * @param line the line to scan
 * @param spans appended with the links found
 */
void org_scan_link_spans(StrView line, OrgDocLinkSpanArray *spans);

// Parses every headline in `lines` into a flat, document-ordered outline.
// Never fails outright -- a file with zero headlines just yields an empty
// `headlines` array with the default/parsed keyword sequence.
/**
 * @brief Parses an org file's lines into a flat, document-ordered outline of headlines.
 * @param lines the full text of the org file, one entry per line
 * @param n the number of lines
 * @param out replaced with the parsed outline (TODO/DONE keyword sequence plus every headline found)
 */
void org_parse_outline(const StrView *lines, size_t n, OrgDocOutline *out);

// A rewritten copy of `headline_line` with its TODO/DONE keyword token
// replaced by `new_keyword` (or `new_keyword` inserted right after the
// stars if the headline currently has none). `todo_keywords`/
// `done_keywords` disambiguate "the first word of the title happens to
// look like a keyword" from an actual keyword token, so callers must pass
// the same sequence org_parse_outline produced for this file.
/**
 * @brief Writes a copy of a headline line with its TODO/DONE keyword token replaced (or inserted if absent).
 * @param headline_line the original "*** KEYWORD [#A] Title :tags:" line
 * @param new_keyword the keyword token to place after the stars
 * @param todo_keywords the file's TODO-side keyword sequence, used to recognize the existing keyword token
 * @param done_keywords the file's DONE-side keyword sequence, used to recognize the existing keyword token
 * @param out set to the rewritten headline line
 */
void org_rewrite_headline_keyword(StrView headline_line, StrView new_keyword, const StrList *todo_keywords,
                                  const StrList *done_keywords, Str *out);

// A rewritten copy of `planning_line` with the SCHEDULED (if
// `is_deadline` is false) or DEADLINE (if true) timestamp's date replaced
// by `new_ts`, leaving the other field on the same line (if present) and
// everything after that timestamp's weekday (time-of-day, repeater)
// untouched. A no-op (the input unchanged) if that keyword isn't present
// on the line.
/**
 * @brief Writes a copy of a SCHEDULED/DEADLINE planning line with that timestamp's date replaced.
 * @param planning_line the original planning line, e.g. "SCHEDULED: <2026-08-25 Tue>"
 * @param is_deadline true to rewrite the DEADLINE timestamp, false to rewrite the SCHEDULED timestamp
 * @param new_ts the replacement date (and time-of-day, if any) to substitute in
 * @param out set to the rewritten planning line, or the input unchanged if the requested keyword isn't present
 */
void org_rewrite_timestamp_in_line(StrView planning_line, bool is_deadline, const OrgDocTimestamp *new_ts, Str *out);

// `ts` shifted by `delta_days` (may be negative), recomputing the
// weekday for the new date. `has_time`/`hour`/`min` are carried over
// unchanged. A no-op if `!ts->present`.
/**
 * @brief Computes a timestamp shifted by a number of days, recomputing its weekday.
 * @param ts the timestamp to shift
 * @param delta_days number of days to add (may be negative to subtract)
 * @param out replaced with the shifted timestamp (a copy of `ts` if `!ts->present`)
 */
void org_shift_timestamp(const OrgDocTimestamp *ts, int delta_days, OrgDocTimestamp *out);

// Formats a *freshly constructed* timestamp (year/month/day/has_time/
// hour/min only -- no repeater) as "<2026-08-25 Tue>" / "<2026-08-25 Tue
// 09:00>". Rewriting an *existing* timestamp in place should go through
// org_rewrite_timestamp_in_line instead, so any repeater/warning suffix survives.
/**
 * @brief Formats a freshly constructed timestamp as an org "<YYYY-MM-DD Day[ HH:MM]>" token.
 * @param ts the timestamp to format (year/month/day/has_time/hour/min only; no repeater is emitted)
 * @param out set to the formatted token, or "" if `!ts->present`
 */
void org_format_timestamp(const OrgDocTimestamp *ts, Str *out);

// Whole-file-regenerating headline builder -- unlike
// org_rewrite_headline_keyword (a single-token surgical edit), this
// rebuilds an *entire* headline line from its parsed parts. Used for the
// two operations where the whole line legitimately IS just these parts
// with nothing else worth preserving: a Kanban title rename, and
// constructing a brand-new headline line for a new card. `level` is
// clamped to >= 1 (a stars count of 0 isn't a headline at all).
/**
 * @brief Builds an entire headline line from its parsed parts (stars, keyword, priority, title, tags).
 * @param level headline depth (number of leading '*'), clamped to >= 1
 * @param todo_keyword the TODO/DONE keyword to place after the stars, or "" to omit it
 * @param priority the priority letter to emit as "[#X]", or 0 to omit it
 * @param title the headline title text
 * @param tags trailing tags to append as ":tag1:tag2:", or empty to omit
 * @param out set to the newly constructed headline line
 */
void org_format_headline_line(int level, StrView todo_keyword, char priority, StrView title, const StrList *tags,
                              Str *out);

// Proleptic-Gregorian day-ordinal conversions (day 0 = 1970-01-01),
// exposed so main.cpp's Gantt renderer can turn a calendar date into an
// x-pixel offset (and a drag's pixel delta back into a day count) without
// duplicating the same civil-calendar arithmetic org_parse_outline/
// org_shift_timestamp already use internally.
/**
 * @brief Converts a proleptic-Gregorian calendar date to a day ordinal (day 0 = 1970-01-01).
 * @param year the calendar year
 * @param month the calendar month (1-12)
 * @param day the calendar day of month
 * @return the day ordinal
 */
long long org_day_number(int year, int month, int day);
/**
 * @brief Converts a day ordinal (day 0 = 1970-01-01) back to a proleptic-Gregorian calendar date.
 * @param day_number the day ordinal to convert
 * @param year set to the resulting calendar year
 * @param month set to the resulting calendar month (1-12)
 * @param day set to the resulting calendar day of month
 */
void org_date_from_day_number(long long day_number, int *year, int *month, int *day);

// Locates the first "#+TODO:" line (org_parse_outline only ever honors the
// first one -- see this header's top comment), or -1 if `lines` has none.
// Exposed so a Kanban column add/rename/delete can find the line to
// rewrite (or know it needs to insert one) without re-implementing
// ParseTodoLine's own prefix check.
/**
 * @brief Locates the first "#+TODO:" line in the file (the only one org_parse_outline honors).
 * @param lines the full text of the org file, one entry per line
 * @param n the number of lines
 * @return the index of the first "#+TODO:" line, or -1 if `lines` has none
 */
int org_find_todo_line_index(const StrView *lines, size_t n);

// Inverse of the "#+TODO:" line parsing folded into org_parse_outline --
// builds "#+TODO: kw1 kw2 | kw3" from separate todo/done keyword lists.
// Deliberately never emits "(x)" fast-select hints: ParseTodoLine tolerates
// their absence, OrgDocOutline never retained them, and every rewrite helper
// above compares keyword tokens without them -- so a keyword list that came
// from a file using fast-select hints loses them once rewritten through
// here (a documented gap, not an oversight).
/**
 * @brief Builds a "#+TODO: kw1 kw2 | kw3" line from separate todo/done keyword lists.
 * @param todo_keywords the TODO-side keywords, emitted before the '|'
 * @param done_keywords the DONE-side keywords, emitted after the '|'
 * @param out set to the formatted "#+TODO:" line (never includes "(x)" fast-select hints)
 */
void org_format_todo_line(const StrList *todo_keywords, const StrList *done_keywords, Str *out);

// Activity-bar Todo panel <-> org file sync (kBuiltinActivityBar, main.cpp;
// Editor::ActivityTodoLoad/ActivityTodoSave in editor.cpp). The panel is a
// flat checklist; an org file is an outline. The mapping: every headline
// carrying a TODO/DONE keyword (any level) is one checklist item, in
// document order; headlines without a keyword (plain section headers) and
// all body text are invisible to the panel but preserved verbatim.
typedef struct OrgDocTodoItem {
    bool done;    // classified against the file's TODO/DONE keyword split
    Str text;     // the headline title (keyword, priority and tags stripped)
    int line;     // 0-based index of the source headline line; -1 = not in the file yet
    int level;    // headline depth, so the panel can indent subtasks
    Str keyword;  // the headline's current keyword ("" for a not-yet-written item)
} OrgDocTodoItem;

typedef ARRAY(OrgDocTodoItem) OrgDocTodoItemArray;

void org_todo_item_init(OrgDocTodoItem *it);
void org_todo_item_free(OrgDocTodoItem *it);
void org_todo_items_free(OrgDocTodoItemArray *items);

// Archived headlines -- an ":ARCHIVE:" tag on the headline itself or on
// any ancestor, org's own tag-inheritance rule for that tag -- are
// invisible to the panel exactly like plain (keywordless) headlines:
// org_todo_list_items never lists them and org_todo_list_apply never
// touches them (so a checklist loaded without them can't delete them as
// "unreferenced" on the next save). The sidebar's 'A' key adds the tag
// through org_todo_list_archive.
#define ORG_ARCHIVE_TAG "ARCHIVE"

/**
 * @brief Lists every keyworded, non-archived headline in an org file as a flat checklist item.
 * @param lines the full text of the org file, one entry per line
 * @param n the number of lines
 * @param items appended with one item per headline with a TODO/DONE keyword outside any :ARCHIVE: subtree, in document order
 */
void org_todo_list_items(const StrView *lines, size_t n, OrgDocTodoItemArray *items);

// Writes a checklist back into the org text it was loaded from, as a set
// of surgical edits rather than a regeneration -- everything the panel
// can't represent (body text, properties, plain headlines, the "#+TODO:"
// line) survives untouched:
//   - an item whose `line` names a keyworded headline and whose `done`
//     differs from that headline's keyword gets its keyword token rewritten
//     (org_rewrite_headline_keyword) to the file's first DONE keyword (done) or
//     first TODO keyword (not done). A headline already on the right side
//     of the split keeps its exact keyword (a DOING item toggled "not
//     done" stays DOING).
//   - a keyworded headline no item refers to is removed along with its
//     whole subtree (body + child headlines), org's own subtree semantics:
//     "clear done" on a DONE parent takes its children with it.
//   - an item with `line == -1` becomes a new level-1 headline appended at
//     the end of the file, "* TODO text" (or the first DONE keyword if
//     `done` is already set).
//   - an item whose `line` no longer names a keyworded headline (the file
//     changed underneath the panel) is ignored rather than re-appended, so
//     a stale panel can't duplicate entries.
// Item `text` is never written back for existing headlines: the panel has
// no rename affordance, and retitling would discard priority cookies etc.
/**
 * @brief Applies a checklist's done-states/additions/removals to org text as minimal line edits.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param items the checklist to reconcile the file with (see the rules above)
 * @param nitems the number of items
 * @param out appended with the rewritten file lines (equal to `lines` when nothing changed)
 */
void org_todo_list_apply(const StrView *lines, size_t n, const OrgDocTodoItem *items, size_t nitems, StrList *out);

// The one write-back org_todo_list_apply deliberately never does: retitle
// the keyworded headline at 0-based index `line`, keeping its stars,
// keyword, priority cookie and tags (org_format_headline_line over the
// parsed parts). Used by the Todo sidebar's 'e' key. Leaves `lines`
// unchanged when `line` doesn't name a keyworded headline (a stale panel,
// same rule as org_todo_list_apply) or `new_title` is empty.
/**
 * @brief Rewrites the title of the keyworded headline at a 0-based line index, preserving keyword, priority and tags.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param line the 0-based index of the headline to retitle
 * @param new_title the replacement title text
 * @param out appended with the rewritten file lines
 */
void org_todo_list_retitle(const StrView *lines, size_t n, int line, StrView new_title, StrList *out);

// The sidebar's 'A' key: tag the keyworded headline at 0-based index
// `line` with ":ARCHIVE:" (appended after any tags it already has, via
// org_format_headline_line over the parsed parts), which drops it -- and
// its whole subtree -- out of the checklist from the next
// org_todo_list_items on, then relocates that whole subtree (headline,
// body, children) to the end of the file so archived items sink to the
// bottom instead of sitting where they were. Leaves `lines` unchanged when
// `line` doesn't name a keyworded headline or it already carries the tag.
/**
 * @brief Adds the :ARCHIVE: tag to the keyworded headline at a 0-based line index and moves its whole subtree to the end of the file.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param line the 0-based index of the headline to archive
 * @param out appended with the rewritten file lines
 */
void org_todo_list_archive(const StrView *lines, size_t n, int line, StrList *out);

// Reorders the checklist: swaps the keyworded headline at 0-based index
// `line` with its previous (`delta < 0`) or next (`delta > 0`) sibling --
// the nearest other headline sharing the same parent, skipping over any
// deeper-level descendants in between (org's own "move subtree past a
// sibling" semantics; a headline never moves in or out of a different
// parent's children this way). Whole subtrees swap together: body,
// properties, clock history, children. Leaves `lines` unchanged, with
// `*new_line` left at `line`, when there is no such sibling or `line`
// doesn't name a keyworded headline.
/**
 * @brief Swaps the keyworded headline at a 0-based line index with its previous or next sibling subtree.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param line the 0-based index of the headline to move
 * @param delta -1 to swap with the previous sibling, +1 for the next
 * @param new_line set to the moved headline's line index afterward (or left at `line` if it didn't move)
 * @param out appended with the rewritten file lines
 */
void org_todo_list_move(const StrView *lines, size_t n, int line, int delta, int *new_line, StrList *out);

// --- Clocking (Todo sidebar's Enter = start/stop, kBuiltinActivityBar) ---
// Same on-disk convention as Editor::OrgClockIn/OrgClockOut (editor.cpp,
// the in-buffer :MepOrgClockIn/Out commands): an open clock is a
// "CLOCK: [YYYY-MM-DD Day HH:MM]" line with nothing after the bracket,
// inside a :LOGBOOK: drawer under its headline; stopping it appends
// "--[end] =>  H:MM". These operate on plain lines so the sidebar can
// clock a headline in a file that isn't the current buffer (or open at
// all). Timestamp bodies are the "YYYY-MM-DD Day HH:MM" text between the
// brackets, as editor.cpp's FormatOrgTimestampNow produces -- the weekday
// is ignored when parsing.
typedef struct OrgDocOpenClock {
    int line;           // 0-based index of the open CLOCK line, -1 if none
    int headline_line;  // 0-based index of the nearest headline above it (-1 if none)
    Str start_ts;       // the bracketed start timestamp body
} OrgDocOpenClock;

void org_open_clock_init(OrgDocOpenClock *c);
void org_open_clock_free(OrgDocOpenClock *c);

/**
 * @brief Checks whether a line is an open (not-yet-closed) org CLOCK entry, i.e. `CLOCK: [timestamp]`.
 * @param line the line to check
 * @param start_ts if non-null, set to the bracketed timestamp body on success
 * @return true if the line is an open clock line
 */
bool org_match_open_clock_line(StrView line, Str *start_ts);

/**
 * @brief Parses a `YYYY-MM-DD Day HH:MM` org timestamp body (weekday ignored, unanchored scan).
 * @param s the text to scan
 * @param y set to the year on success
 * @param mo set to the month on success
 * @param d set to the day on success
 * @param hh set to the hour on success
 * @param mm set to the minute on success
 * @return true if a timestamp was found
 */
bool org_parse_clock_timestamp(StrView s, int *y, int *mo, int *d, int *hh, int *mm);

/**
 * @brief Finds the first open CLOCK line in an org file and the headline it belongs to.
 * @param lines the full text of the org file
 * @param n the number of lines
 * @param out an initialized clock, filled in (line == -1 when none is running)
 */
void org_find_open_clock(const StrView *lines, size_t n, OrgDocOpenClock *out);

// Inserts "  CLOCK: [now_ts]" under the headline at 0-based `headline_line`:
// at the top of its existing :LOGBOOK: drawer, else in a new drawer right
// after the headline's planning line and :PROPERTIES: drawer (if any),
// org's own drawer order. Leaves `lines` unchanged when `headline_line`
// isn't a headline or a clock is already open anywhere in the file (only
// one may run at a time, same rule as Editor::OrgClockIn).
/**
 * @brief Starts a clock under a headline by inserting an open CLOCK line into its LOGBOOK drawer.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param headline_line the 0-based index of the headline to clock
 * @param now_ts the start timestamp body to write, e.g. "2026-09-05 Sat 10:00"
 * @param out appended with the rewritten file lines (equal to `lines` if nothing could be started)
 */
void org_clock_start_lines(const StrView *lines, size_t n, int headline_line, StrView now_ts, StrList *out);

// Closes the first open CLOCK line as "CLOCK: [start]--[now_ts] =>  H:MM";
// `minutes` (if non-null) receives the elapsed whole minutes (clamped at
// 0). Leaves `lines` unchanged, with `minutes` = -1, when none is open.
/**
 * @brief Stops the first open clock in an org file, writing its end timestamp and duration.
 * @param lines the current full text of the org file
 * @param n the number of lines
 * @param now_ts the end timestamp body to write
 * @param minutes if non-null, set to the elapsed whole minutes (-1 when no clock was open)
 * @param out appended with the rewritten file lines (equal to `lines` when no clock was open)
 */
void org_clock_stop_lines(const StrView *lines, size_t n, StrView now_ts, int *minutes, StrList *out);

// --- Org tables: the rendered display layout (Editor::OrgTableWrapScan) ---
// A table is *rendered* narrower than it is stored, for either of two
// reasons: its aligned width runs past `:set textwidth`, so the columns
// are re-budgeted to fit the line width and any cell too long for its
// column wraps onto continuation lines (one stored row drawing as
// several); or its cells are simply narrower drawn than stored, because
// concealment stood their link markup down to a description, and laying
// the columns out on the rendered widths closes the gutter the file's
// own padding leaves behind. The caller decides which applies -- the
// planner reports the first as `wrapped` and the second falls out of
// comparing its layout against the stored rows. Display-only,
// deliberately:
// wrapping in the file would be valid org (a continuation row is an
// ordinary row with an empty first cell, which is what Emacs'
// `org-table-wrap-region` writes) but it is a *semantic* edit -- it adds
// rows, so spreadsheet references like `@3$2` shift under it, and a
// continuation row can never be reliably told back apart from a row whose
// first cell is genuinely empty, making the wrap one-way. Nothing here
// touches a buffer; it hands back strings for the renderer to draw.
//
// Pure functions over already-parsed cells (the `|`-splitting itself stays
// in editor.cpp, which had it first) so the whole width/wrap policy is
// testable without a GL context -- org_doc_test.cpp.

// One link inside a table cell, as it lands in the text the cell is
// *planned* from -- which is the cell as drawn, so a bracket link
// concealed down to its description spans the description and not the
// markup (byte offsets, half-open, the same convention OrgDocLinkSpan
// uses).
typedef struct OrgDocTableCellLink {
    int start;
    int end;
    Str target;  // "" for an emphasis span (below): styled, not followed
    // True when the span is a description standing in for hidden markup,
    // false when it is the link's own raw text (a bare URL, or a bracket
    // link with concealment off). Editor::OrgLinkScan underlines the
    // second and not the first -- the underline is what tells you an
    // unconcealed run of text is a link -- and the table layout has to
    // make the same distinction or the two renderers disagree about what
    // the same link looks like.
    bool concealed;
    // An emphasis span stood down to its text (OrgDocCellEmphasisStyle): how
    // the renderer draws it. Empty / false for a link, which is drawn as
    // links are.
    Str hl;
    bool bold, italic, underline, strike;
} OrgDocTableCellLink;

typedef ARRAY(OrgDocTableCellLink) OrgDocTableCellLinkArray;

void org_table_cell_link_free(OrgDocTableCellLink *l);
void org_table_cell_links_free(OrgDocTableCellLinkArray *a);

// How a cell's emphasis (`*bold*`, `/italic/`, `_underline_`, `+strike+`,
// `=mono=`, `~code~`) is drawn once its markers are stood down: one entry
// per marker, in the order `*/_+=~`. The editor fills these from its
// style sheet (Editor::DocSheetStyle); the planner knows nothing of looks.
typedef struct OrgDocCellEmphasisStyle {
    StrView hl;
    bool bold, italic, underline, strike;
} OrgDocCellEmphasisStyle;

// A table cell as it is drawn: every `[[target][description]]` on it
// stood down to `description` when `conceal` is set, and every bare
// `http(s)://...` left as its own text either way -- exactly what
// Editor::OrgLinkScan conceals and leaves alone on an ordinary row.
//
// This is what the wrap planner below has to be fed, and the reason this
// exists at all: a cell measured and wrapped as its raw markup is
// budgeted columns for characters that never reach the screen, so a
// table of `[[file:docs/lua-api.org][Lua API]]` links is re-budgeted as
// if its first column held fifty columns of text instead of the seven it
// draws as -- wrapping a table that fits, and hard-splitting the URL
// inside the markup across two rendered lines when it really doesn't.
// Link formatting comes first; the columns are then laid out around what
// it leaves.
//
// `emphasis` (six entries, or NULL for none): with `conceal`, every
// emphasis span outside a link is stood down to its text too and reported
// among `links` with its style, as Editor::OrgHighlightEmphasis conceals
// the same markup on an ordinary row.
/**
 * @brief Renders a table cell as drawn, standing each bracket link down to its description.
 * @param cell the cell's stored text, already trimmed
 * @param conceal true when markup concealment is on (Editor::OrgConcealVisible)
 * @param links optional; replaced with each link's span in the returned text, in column order
 * @param emphasis optional; the six emphasis styles (see above)
 * @param out set to the cell's display text (`cell` itself when it holds no links)
 */
void org_table_cell_display_text(StrView cell, bool conceal, OrgDocTableCellLinkArray *links,
                                 const OrgDocCellEmphasisStyle *emphasis, Str *out);

// One table row as the planner sees it: either a `|---+---|` rule or a
// row of trimmed cell texts.
typedef struct OrgDocTableCells {
    bool is_sep;
    StrList cells;
    // Links inside `cells`, one entry per cell, as spans into that
    // cell's own text (org_table_cell_display_text's output). Left short
    // or empty by a caller with no links to report -- a cell index past
    // the end of this simply carries none.
    ARRAY(OrgDocTableCellLinkArray) links;
} OrgDocTableCells;

void org_table_cells_free(OrgDocTableCells *r);

// One link on a rendered line, in that line's own columns: the planner
// carries each cell's links through the wrap so the renderer has
// something to style and follow. A link whose description wraps onto two
// lines is reported once per line, over just the part that landed there.
typedef struct OrgDocTableWrapLink {
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocTableWrapLink)
#endif
    int col_start;  // byte offset into the line's text
    int col_end;
    MEP_ORG_FIELD(mep_cxx::StrField, Str) target;  // "" for an emphasis span (OrgDocTableCellLink::hl and flags)
    bool concealed;  // see OrgDocTableCellLink::concealed
    MEP_ORG_FIELD(mep_cxx::StrField, Str) hl;
    bool bold, italic, underline, strike;
} OrgDocTableWrapLink;

typedef ARRAY(OrgDocTableWrapLink) OrgDocTableWrapLinkArray;

// One line a stored row draws as: its text, plus the links on it. A
// wrapped row's own text never reaches the screen and its decorations
// are skipped (see Buffer::org_table_wrap_rows, editor.h), so anything
// the renderer needs to style has to arrive here.
typedef struct OrgDocTableWrapLine {
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocTableWrapLine)
#endif
    MEP_ORG_FIELD(mep_cxx::StrField, Str) text;
    MEP_ORG_FIELD(mep_cxx::ListField<OrgDocTableWrapLink>, OrgDocTableWrapLinkArray) links;
} OrgDocTableWrapLine;

typedef ARRAY(OrgDocTableWrapLine) OrgDocTableWrapLineArray;

void org_table_wrap_link_init(OrgDocTableWrapLink *l);
void org_table_wrap_link_free(OrgDocTableWrapLink *l);
void org_table_wrap_link_copy(OrgDocTableWrapLink *dst, const OrgDocTableWrapLink *src);  // dst uninitialized: filled
void org_table_wrap_line_init(OrgDocTableWrapLine *l);
void org_table_wrap_line_free(OrgDocTableWrapLine *l);
void org_table_wrap_line_copy(OrgDocTableWrapLine *dst, const OrgDocTableWrapLine *src);  // dst uninitialized: filled
void org_table_wrap_lines_free(OrgDocTableWrapLineArray *a);

// One run of a laid-out row as drawn, and the bytes of the stored row it
// stands for -- what lets a renderer put the row's own decorations (its
// colours, a selection, the caret) on a layout whose columns are nothing
// like the stored line's. A `verbatim` run is those bytes themselves, one
// for one; any other is drawn *instead* of them (a concealed markup's
// replacement, a formula's render), whole. mepml's tables carry these
// (Editor::MepmlTableLayout); org's rows, which carry their links on the
// line itself, have none. (Nothing in org_doc.c lays them out.)
typedef struct OrgDocTableWrapRun {
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocTableWrapRun)
#endif
    int src_start, src_end;  // bytes of the stored row
    int line;                // index into the row's lines
    int col_start, col_end;  // bytes of that line's text
    bool verbatim;           // default true
    // A formula's render, drawn over the blank columns reserved for it:
    // its picture, and that picture's height and baseline (pixels from
    // its top, -1 for none) -- OrgLatexInlineSpan's own.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) math;
    int math_height;
    float math_baseline;  // default -1
} OrgDocTableWrapRun;

typedef ARRAY(OrgDocTableWrapRun) OrgDocTableWrapRunArray;

void org_table_wrap_run_init(OrgDocTableWrapRun *r);
void org_table_wrap_run_free(OrgDocTableWrapRun *r);
void org_table_wrap_run_copy(OrgDocTableWrapRun *dst, const OrgDocTableWrapRun *src);  // dst uninitialized: filled

typedef struct OrgDocTableWrapPlan {
    // True when the table did not fit the budget and its columns had to
    // be re-budgeted (so some cell wrapped onto continuation lines).
    // False does *not* mean the layout is unusable: `col_widths`/`rows`
    // always hold a complete one, at the table's natural rendered
    // widths, which is exactly what a caller wanting to close a
    // concealed table's gutter draws. It only means nothing had to give.
    bool wrapped;
    OrgIntArray col_widths;                  // content columns, excluding each cell's ` ` padding
    ARRAY(OrgDocTableWrapLineArray) rows;    // per input row, the line(s) it draws as
} OrgDocTableWrapPlan;

void org_table_wrap_plan_free(OrgDocTableWrapPlan *plan);

// Where one byte of a cell's text is drawn in its row's layout: the
// layout line, and the byte offset into that line's text. (One type for
// both languages: plain data, MEP_DEFAULT keeps the C++ initializers.)
typedef struct OrgTableWrapPos {
    int line MEP_DEFAULT(0);
    int col MEP_DEFAULT(0);
} OrgTableWrapPos;

typedef ARRAY(OrgTableWrapPos) OrgDocTableWrapPosList;
typedef ARRAY(OrgDocTableWrapPosList) OrgDocTableWrapPosLists;

void org_table_wrap_pos_lists_free(OrgDocTableWrapPosLists *p);

// One row laid out at the given column widths -- org_plan_table_wrap's own
// per-row step, so a row laid out on its own (the cursor's, with its
// markup showing) lines up with the rest of the plan. `cell_pos`, when
// given, gets one list per column of cell.len + 1 positions: where each
// byte of that cell's text (and the spot just past its end) is drawn.
/**
 * @brief Lays out one table row at fixed column widths.
 * @param row the row's cells (or a rule)
 * @param widths the content width of each column
 * @param cols the number of columns
 * @param indent the display column the leading `|` sits at
 * @param out appended with the line(s) the row draws as
 * @param cell_pos optional; replaced with where each byte of each cell lands
 */
void org_layout_table_row(const OrgDocTableCells *row, const int *widths, size_t cols, int indent,
                          OrgDocTableWrapLineArray *out, OrgDocTableWrapPosLists *cell_pos);

/**
 * @brief Measures a string in display columns (one per codepoint), not bytes.
 * @param s the text to measure
 * @return the number of codepoints in `s`
 */
int org_table_display_width(StrView s);

// Greedy word wrap at `width` display columns: breaks on spaces, and only
// splits a word mid-way when the word alone is wider than the column.
// Always produces at least one (possibly empty) line, so a blank cell still
// occupies its row.
/**
 * @brief Wraps text to a column width, breaking on spaces and splitting only over-wide words.
 * @param text the cell text to wrap
 * @param width the target width in display columns (values below 1 are treated as 1)
 * @param out appended with the wrapped lines, never none
 */
void org_table_wrap_cell(StrView text, int width, StrList *out);

// Chooses column widths for a table rendered within `budget` display
// columns (`:set textwidth`), counting the `indent` the table's leading
// `|` sits at plus the `| ` / ` | ` chrome every row carries.
//
// Columns narrower than an equal share keep their natural width and only
// the wide ones give up columns (a water-filling split, so a table of one
// long prose column beside three short ones spends the budget on the
// prose rather than shaving all four evenly). A column is never widened
// past its own longest cell, and never shrunk below
// ORG_TABLE_MIN_COL_WIDTH unless the budget leaves no choice.
/**
 * @brief Plans a table's rendered column widths and per-row wrapped lines for a line-width budget.
 * @param rows the table's parsed rows, in order
 * @param nrows the number of rows
 * @param budget the total rendered width to fit, in display columns (`:set textwidth`)
 * @param indent the display column the table's leading `|` sits at
 * @param plan replaced with the plan; `wrapped` is false when the table already fits
 */
void org_plan_table_wrap(const OrgDocTableCells *rows, size_t nrows, int budget, int indent,
                         OrgDocTableWrapPlan *plan);

// The narrowest a column is squeezed to while any wider one still has
// columns to give up -- below this a prose cell wraps to one or two words
// per line and reads worse than a table running past the margin.
#define ORG_TABLE_MIN_COL_WIDTH 6

// --- Org inline images: the drawn figure's geometry -------------------
// (Buffer::org_image_rows / Editor::OrgImagesVisible(), DrawPane in
// main.cpp)
//
// An inline image is laid out against org's own text column -- `:set
// textwidth`, the same measure a LaTeX export's \linewidth stands for
// and the same one an org block card already sizes itself to -- not
// against the pane, so widening a split doesn't blow every figure up to
// fill it. Within that column a figure is drawn at
// ORG_IMAGE_WIDTH_FRACTION of it, or at its own native pixel size if that
// is smaller (an 80px icon stays an 80px icon rather than being
// upscaled into a blurry banner), and centered in it.
//
// The vertical room it claims follows from that drawn height rather than
// being a fixed budget the image is letterboxed inside -- a wide, short
// plot reserves a few line-heights, a tall portrait reserves many, and
// neither leaves empty rows above or below. That makes the slot count
// per-image data, which the four walkers that must agree on a row's
// height -- DrawPane's row loop, its block-card slot walk, its cursor-Y
// lookup (all main.cpp) and Editor::UpdateScrollForPane (editor.cpp) --
// all read back through Editor::OrgImageLayoutForRow, the same
// agreement org LaTeX fragments' own per-entry `slots` is under.

// The text width assumed when `:set textwidth` is off (0) -- org's own
// conventional measure, and this setting's own default.
#define ORG_IMAGE_LINE_WIDTH_CHARS 80
#define ORG_IMAGE_WIDTH_FRACTION 0.8f
// Ceiling on one figure's height, in line-heights: past this the image
// is scaled down further (not cropped or letterboxed, so "no dead space"
// still holds) so a single very tall portrait can't claim several
// screenfuls of scroll on its own.
#define ORG_IMAGE_MAX_SLOTS 40
// What a row claims when the image's own size isn't known yet (its
// header couldn't be sniffed -- see image_codec::Dimensions): enough to
// show something without punching a screen-tall hole in the buffer.
#define ORG_IMAGE_UNKNOWN_SLOTS 8

// Where and how big one inline image is drawn, plus the vertical room it
// reserves. `offset_x` is measured from the text column's left edge (the
// same x a plain row's first character starts at).
typedef struct OrgImageLayout {
    float width MEP_DEFAULT(0.0f);
    float height MEP_DEFAULT(0.0f);
    float offset_x MEP_DEFAULT(0.0f);
    int slots MEP_DEFAULT(1);
} OrgImageLayout;

/**
 * @brief Lays out one org inline image: its drawn size, its centering offset, and the
 * line-heights it reserves.
 * @param px_w the image's native pixel width (<=0 if unknown)
 * @param px_h the image's native pixel height (<=0 if unknown)
 * @param char_width the renderer's monospace advance width, in pixels
 * @param line_height the renderer's line height, in pixels
 * @param avail_cols how many columns of text actually fit in the pane (Pane::text_cols)
 * @param text_cols org's text width in columns (`:set textwidth`; <=0 falls back to
 * ORG_IMAGE_LINE_WIDTH_CHARS)
 * @param out set to the layout; `slots` is what every slot-counting site must reserve for the row
 */
void org_image_layout_for(int px_w, int px_h, float char_width, float line_height, int avail_cols, int text_cols,
                          OrgImageLayout *out);

// --- Per-src-block language-server status (<leader>ots) ---
// One `#+begin_src` block's language-server state, rendered as a line of
// text along the bottom edge of the block's card (DrawPane, main.cpp),
// under a rule separating it from the code above.
//
// The facts themselves can only come from Lua: the org->LSP bridge
// (kBuiltinOrgPolyglot, main.cpp) owns the shadow files, the per-block
// clients and the server registry, none of which C++ has a view of. Lua
// reports them per block (mep.buf_set_org_lsp_status) and this pure half
// turns them into the one line actually drawn -- kept here rather than in
// the Lua chunk or inline in DrawPane so the wording, the pluralization
// and the severity ranking are testable without a GL context
// (org_doc_test.cpp).
typedef enum OrgDocLspState {
    // The block has no language tag, no org-babel entry, or no LSP server
    // registered for its language -- nothing will ever attach.
    ORG_LSP_UNSUPPORTED,
    // A server is registered, but this block has no client yet. The bridge
    // attaches lazily (the first time an LSP feature runs inside the block),
    // so this is the resting state of an untouched block, not a failure.
    ORG_LSP_IDLE,
    // Client process spawned; its `initialize` response hasn't come back.
    ORG_LSP_STARTING,
    // Initialized and answering.
    ORG_LSP_READY,
    // A client was started for this block and is gone now -- the process
    // exited, or the spawn itself failed.
    ORG_LSP_EXITED,
} OrgDocLspState;

typedef struct OrgDocLspStatus {
    OrgDocLspState state;
    // `#+begin_src <lang>`'s language tag as written, "" when the block has
    // none (which is itself a reason for ORG_LSP_UNSUPPORTED).
    StrView lang;
    // The mep.lsp_servers registry key that resolved for `lang`
    // ("pyright", "clangd", ...), "" when none did.
    StrView server;
    // Diagnostics whose range starts on one of the block's body rows,
    // already translated back to org line numbers by the bridge. `hints`
    // merges LSP severity 3 (Information) and 4 (Hint), which a one-line
    // status has no room to tell apart.
    int errors;
    int warnings;
    int hints;
} OrgDocLspStatus;

// One block's status as a buffer keeps it (Buffer::org_lsp_status_rows):
// OrgDocLspStatus with its strings owned. C++ names it OrgLspStatus.
typedef struct OrgLspStatus {
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgLspStatus)
#endif
    MEP_ORG_ENUM_FIELD(OrgLspState, OrgDocLspState) state;
    MEP_ORG_FIELD(mep_cxx::StrField, Str) lang;  // see OrgDocLspStatus
    MEP_ORG_FIELD(mep_cxx::StrField, Str) server;
    int errors;
    int warnings;
    int hints;
} OrgLspStatus;

void org_lsp_status_init(OrgLspStatus *st);
void org_lsp_status_free(OrgLspStatus *st);
void org_lsp_status_copy(OrgLspStatus *dst, const OrgLspStatus *src);  // dst uninitialized: filled
// A borrowed view of `st`.
OrgDocLspStatus org_lsp_status_view(const OrgLspStatus *st);

// How loudly the line is drawn. The counts outrank the state: a `ready`
// server reporting three errors is an error line, not a healthy one.
typedef enum OrgDocLspStatusTone {
    ORG_LSP_TONE_MUTED,
    ORG_LSP_TONE_OK,
    ORG_LSP_TONE_WARN,
    ORG_LSP_TONE_ERROR
} OrgDocLspStatusTone;

/**
 * @brief Renders one block's language-server status as the single line drawn under its code.
 * @param st The block's reported state, server and diagnostic counts.
 * @param out Set to the status line; never empty.
 */
void org_format_lsp_status(const OrgDocLspStatus *st, Str *out);

/**
 * @brief Picks the color bucket a status line is drawn in.
 * @param st The block's reported state, server and diagnostic counts.
 * @return ERROR/WARN when diagnostics or a dead client say so, OK for a healthy attached server, MUTED otherwise.
 */
OrgDocLspStatusTone org_lsp_status_tone_of(const OrgDocLspStatus *st);

/**
 * @brief Maps the bridge's state name ("idle", "starting", "ready", "exited") to its enum.
 * @param name The state name as Lua reports it; anything unrecognized is ORG_LSP_UNSUPPORTED.
 * @return The parsed state.
 */
OrgDocLspState org_lsp_state_from_name(StrView name);

// The play button a `#+begin_src` card's title bar carries (DrawPane,
// main.cpp): clicking it runs that block through the same org-babel
// machinery C-c C-c / `:MepOrgBabelExecute` already drives.
//
// Whether the button is there at all -- and whether it is drawn live or
// muted -- is decided from the block's own header, which is the one part
// of this worth testing without a GL context: the rules are exactly the
// ones the *execution* path enforces (a language it can resolve, and org's
// own `:eval` gate), so the button must not promise a run that
// mep.org_babel_execute would then refuse.
typedef enum OrgDocBlockPlay {
    // Not a src block (`quote`, `example`, `export`, ...), or one still
    // being typed with no `#+end_src` yet -- there is nothing to run.
    ORG_BLOCK_PLAY_HIDDEN,
    // A src block whose run would fail or be refused before it started:
    // no language tag, or `:eval no`/`:eval never`. Drawn muted, and still
    // clickable -- the click produces the warn toast that says which of
    // the two it is, which is more use than a control that does nothing.
    ORG_BLOCK_PLAY_DISABLED,
    // Runnable as far as the header can tell. Whether the interpreter is
    // actually on $PATH is mep_org_babel_resolve_lang's business, at click
    // time; the card is drawn once per frame and must not shell out.
    ORG_BLOCK_PLAY_READY,
} OrgDocBlockPlay;

// One block's header as the play button reads it.
typedef struct OrgDocBlockPlayInput {
    bool is_src;
    // A `#+end_src` was found for this block (OrgBlockCard::end_row >= 0).
    bool closed;
    // `#+begin_src <lang>`'s tag as written ("python", "C++"), "" when the
    // block has none.
    StrView lang;
    // The `:eval` header arg's value, "" when the block has no `:eval`.
    // Only `no`/`never` disable the button, matching the check in
    // mep.org_babel_execute: `no-export`/`query` and friends still run
    // when the user asks for this one block by hand.
    StrView eval_arg;
} OrgDocBlockPlayInput;

/**
 * @brief Decides whether a block card draws a play button, and whether it is live or muted.
 * @param in The block's header as parsed for its card.
 * @return HIDDEN for anything unrunnable by kind, DISABLED for a src block whose run would be refused, READY otherwise.
 */
OrgDocBlockPlay org_block_play_for(const OrgDocBlockPlayInput *in);

/**
 * @brief Renders the play button's hover tooltip: what a click will do, or why it won't.
 * @param in The block's header as parsed for its card.
 * @param out Set to the tooltip text; "" when the block has no button (HIDDEN).
 */
void org_block_play_hint(const OrgDocBlockPlayInput *in, Str *out);

// --- Block settings (the card's gear button, Mode::OrgBlockSettings) ------
//
// The settings popup a block card's gear button opens: every header
// argument org honors for that block, each with the kind of input it
// actually takes, and the two pure operations the popup needs -- reading
// one option's current value out of a block's header, and writing a new
// one back into the line it lives on.
//
// All of it is here rather than in the editor for the usual reason the
// org stack splits this way: the catalog and the line rewriting are
// decidable from text alone, so they can be tested without a GL context
// (org_doc_test.cpp), leaving editor.cpp with the mode's state machine
// and main.cpp with the drawing.
typedef enum OrgDocHeaderArgKind {
    // One of a fixed list of words. The list always starts with "",
    // which means "not written on this block at all" -- clearing an
    // option and setting it to org's own default are different things
    // (`:cache no` is not the same as no `:cache` when a `#+PROPERTY:`
    // sets one file-wide), so the popup can express both.
    ORG_HEADER_ARG_CHOICE,
    // A number, stepped by `step` and clamped to [min_value, max_value].
    ORG_HEADER_ARG_NUMBER,
    // Free text (a filename, a session name, a compiler flag list).
    ORG_HEADER_ARG_TEXT,
    // A bare `-n`/`+n`/`-r`/`-k` block switch rather than a `:key value`
    // argument: written in the switch region between the block's
    // language and its first `:key`, and either present or absent.
    ORG_HEADER_ARG_SWITCH,
} OrgDocHeaderArgKind;

// One row of the settings popup: what to show, what kind of input it
// takes, and which header argument it writes.
typedef struct OrgDocHeaderArgSpec {
    // Section heading drawn above this row, "" to continue the previous
    // section. Purely a display grouping -- navigation skips headings.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) section;
    // The header-arg key without its colon ("results", "tangle"), or the
    // switch token itself ("-n") for ORG_HEADER_ARG_SWITCH.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) key;
    // The row's label, which is not always ":" + key: the four `:results`
    // rows all write the same key and say which part of it they own.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) label;
    MEP_ORG_FIELD(OrgHeaderArgKind, OrgDocHeaderArgKind) kind;
    // CHOICE/SWITCH: the values offered, in cycle order, "" first.
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) choices;
    // NUMBER only. `default_value` is where the first j/k press lands
    // when the option isn't written on the block yet -- the value org (or
    // the language's own plotting defaults) would have used anyway, so
    // stepping an unset option starts somewhere sensible instead of at 0.
    double min_value;
    double max_value;
    double step;
    double default_value;
    // For the four `:results` rows: which class of org's up-to-four
    // space-separated `:results` words this row owns ("collection",
    // "type", "format", "handling"). "" for every other spec, which owns
    // its key's whole value.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) facet;
    // One line under the list explaining what the focused option does.
    MEP_ORG_FIELD(mep_cxx::StrField, Str) hint;

    // --- Presentation, used only by mep's own Settings panel ------------
    //
    // Every field below is additive and defaults to "behave exactly as
    // before", which is what lets the org-block side of this shared
    // widget stay untouched: org's own specs (org_header_arg_specs_for)
    // never set any of them, so they never take any of the paths they
    // unlock.

    // Pick the value from a list that opens over the panel, rather than
    // stepping it in place with Ctrl-N/Ctrl-P. For a row with more
    // choices than a reader can hold in their head -- 63 colour schemes --
    // stepping one at a time is not a chooser, it is a search by
    // exhaustion.
    bool list_popup;
    // What to show for each `choices` entry, parallel to it; an empty
    // entry (or a short list) falls back to the value itself. A model
    // id is what the API wants and not what a person recognises it by.
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) choice_labels;
    // Group heading drawn above a choice in the open list, "" to continue
    // the previous group. Deliberately the same shape `section` already
    // has for rows -- a heading carried on the entry it precedes -- so
    // there is one idea here, used twice, rather than two.
    MEP_ORG_FIELD(mep_cxx::StrListField, StrList) choice_groups;
    // Apply each choice as the highlight moves over it, before anything
    // is committed, and put the original back if the list is cancelled.
    // Only meaningful with list_popup. This is the one place in the popup
    // where Escape reverts rather than keeping what you did: a cancel
    // that kept the preview would leave the UI wearing a theme the user
    // just backed out of.
    bool live_preview;
    // A filter that matches no choice can be committed as typed. For the
    // OpenAI model row, whose list cannot be exhaustive -- any
    // OpenAI-compatible server has its own model names (see
    // help/ai-commands.org on mep.ai_base_url) -- so the list must not
    // close the door on typing one.
    bool allow_custom;
    // A TEXT row whose value is prose rather than a word: drawn as a
    // wrapped box across the panel's width with its label above it,
    // instead of a one-line field in the value column. A 200-character
    // prompt in a 14-character field is not editable.
    bool wide_text;
#ifdef __cplusplus
    MEP_ORG_VALUE_MEMBERS(OrgDocHeaderArgSpec)
#endif
} OrgDocHeaderArgSpec;

typedef ARRAY(OrgDocHeaderArgSpec) OrgDocHeaderArgSpecArray;

void org_header_arg_spec_init(OrgDocHeaderArgSpec *spec);
void org_header_arg_spec_free(OrgDocHeaderArgSpec *spec);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void org_header_arg_spec_copy(OrgDocHeaderArgSpec *dst, const OrgDocHeaderArgSpec *src);
void org_header_arg_specs_free(OrgDocHeaderArgSpecArray *specs);

/**
 * @brief Reports whether a block kind has header arguments worth a settings popup.
 * @param block_kind The lowercased block word ("src", "example", "quote", ...).
 * @return True for the kinds org reads options from (`src` and `example`), false otherwise.
 */
bool org_block_has_settings(StrView block_kind);

/**
 * @brief Builds the settings popup's rows for one block: the common header args, then the
 * ones only that language takes.
 * @param block_kind The lowercased block word ("src", "example", ...).
 * @param lang The block's language tag as written ("python", "C++"), "" when it has none.
 * @param out Appended with the specs in display order; nothing when the kind has no settings.
 */
void org_header_arg_specs_for(StrView block_kind, StrView lang, OrgDocHeaderArgSpecArray *out);

/**
 * @brief Classifies one `:results` word into the facet it belongs to.
 * @param word A single `:results` word ("output", "table", "raw", "silent").
 * @return "collection", "type", "format", "handling", or "" for a word org doesn't know (static strings).
 */
const char *org_results_facet_of(StrView word);

/**
 * @brief Reads one facet out of a whole `:results` value.
 * @param results The block's `:results` value ("output table replace"), "" when unset.
 * @param facet The facet wanted ("collection", "type", "format", "handling").
 * @param out Set to that facet's word, or "" when the value names none.
 */
void org_results_facet_value(StrView results, StrView facet, Str *out);

/**
 * @brief Computes a `:results` value with one facet replaced (or removed), the other words kept in place.
 * @param results The current `:results` value, "" when unset.
 * @param facet The facet to write ("collection", "type", "format", "handling").
 * @param word The word to put there, or "" to drop that facet entirely.
 * @param out Set to the rewritten value; "" when nothing is left, which the caller writes as "remove :results".
 */
void org_results_with_facet(StrView results, StrView facet, StrView word, Str *out);

/**
 * @brief Whether a drop-down filter matches a choice, ignoring ASCII case.
 *
 * The Settings panel's drop-down narrowing. Both the input handler (which choice the
 * highlight may land on) and the renderer (which entries are drawn) have to agree exactly
 * about what matches, or a click lands on a different entry than the one under the pointer --
 * so there is one function and they both call it. ASCII-only folding is deliberate: the
 * things filtered here are option values and labels (theme names, model ids), which are
 * ASCII by construction.
 * @param haystack The choice's value or label.
 * @param needle The typed filter; empty always matches.
 * @return True on a substring match.
 */
bool org_settings_filter_match(StrView haystack, StrView needle);

/**
 * @brief Quotes a header-arg value if it needs it, so it survives the reparse as one value.
 * @param value The raw value text.
 * @param out Set to the value, wrapped in double quotes when it contains a token-boundary colon that
 * would otherwise be read as the start of the next argument; unchanged otherwise.
 */
void org_quote_header_arg_value(StrView value, Str *out);

/**
 * @brief Formats a number as a header-arg value, without a trailing ".0".
 * @param v The value.
 * @param out Set to its shortest exact-enough spelling ("7", "6.5").
 */
void org_format_header_arg_number(double v, Str *out);

/**
 * @brief Steps a numeric option's value up or down, clamped to the spec's range.
 * @param spec The option's spec (supplies step/min/max and the starting point for an unset value).
 * @param value The current value as written, "" when the option is unset.
 * @param direction +1 to increment, -1 to decrement.
 * @param out Set to the new value, formatted the way it will be written.
 */
void org_step_header_arg_number(const OrgDocHeaderArgSpec *spec, StrView value, int direction, Str *out);

/**
 * @brief Writes one `:key value` header argument into a block header line, in place.
 * @param line The `#+begin_...` or `#+HEADER:` line to rewrite.
 * @param key The header-arg key without its colon.
 * @param value The value to write, or "" to remove the argument entirely.
 * @param out Set to the rewritten line. An argument already on the line is replaced where it sits
 * (the rest of the line is left byte-for-byte alone); a new one is appended at the end.
 */
void org_set_header_arg_on_line(StrView line, StrView key, StrView value, Str *out);

/**
 * @brief Reports whether a block header line already carries a given bare switch.
 * @param line The `#+begin_...` line.
 * @param sw The switch token ("-n", "+n", "-r", "-k").
 * @return True when the switch is present in the line's switch region.
 */
bool org_block_line_has_switch(StrView line, StrView sw);

/**
 * @brief Adds or removes a bare block switch on a `#+begin_...` line.
 * @param line The line to rewrite.
 * @param sw The switch token ("-n", "+n", "-r", "-k").
 * @param on True to add it (if absent), false to remove it (if present).
 * @param out Set to the rewritten line; a switch is added after the block's language and before its
 * first `:key` argument, which is where org reads switches from.
 */
void org_set_block_switch_on_line(StrView line, StrView sw, bool on, Str *out);

// --- Babel header arguments: the values the *execution* path reads -------
//
// The settings popup writes header arguments with the full org grammar
// (multi-word values, quoted values, `#+HEADER:` lines), but babel used
// to read them back with a single-whitespace-token matcher over the
// `#+begin_src` line alone -- so `:dir ~/my notes`, `:flags -O2 -Wall`
// and anything written onto a `#+HEADER:` line were silently ignored.
// These are the readers that close that gap; they take the *arguments*
// text (what follows the language tag), not a whole line, so the same
// code serves a `#+begin_src` line, a `#+HEADER:` line and a
// `#+PROPERTY: header-args` line.

/**
 * @brief Reads one header argument's value out of a header-args string.
 * @param args The arguments text (everything after the block's language tag).
 * @param key The key to read, without its leading colon, matched case-insensitively.
 * @param out Set to the value with surrounding whitespace and one layer of matching quotes removed;
 * "" both for an absent key and for a bare valueless one (use org_header_arg_present to tell them apart).
 */
void org_header_arg_value(StrView args, StrView key, Str *out);

/**
 * @brief Reports whether a header-args string mentions a key at all.
 * @param args The arguments text.
 * @param key The key to look for, without its leading colon.
 * @return True when the key is written, whatever its value.
 */
bool org_header_arg_present(StrView args, StrView key);

/**
 * @brief Splits every `:key value` pair out of a header-args string, in written order.
 * @param args The arguments text.
 * @param keys Appended with the keys, lowercased.
 * @param values Appended with the values (parallel to `keys`), unquoted; repeated keys are kept
 * (`:var` is accumulated by org, and the caller decides later-wins for the rest).
 */
void org_header_arg_pairs(StrView args, StrList *keys, StrList *values);

/**
 * @brief Merges header-args strings in increasing precedence order into one args string.
 * @param layers The args texts, least-significant first (`#+PROPERTY:`, then `#+HEADER:`
 * lines in document order, then the `#+begin_src` line's own).
 * @param n The number of layers.
 * @param out Set to one args string carrying the winning value for every key, with every `:var`
 * from every layer preserved.
 */
void org_merge_header_args(const StrView *layers, size_t n, Str *out);

// --- Shell expansion inside a header argument ----------------------------
//
// `:flags $(pkg-config --cflags datamunge)` is the only practical way to
// give a compiled block the include/library flags a real project is
// described by, so the compile/run argument lists (`:flags`, `:libs`,
// `:cmdline`) run their value through the expansion below before it is
// split into words. Org itself spells this with an Emacs-Lisp value; mep
// has no Emacs, so it spells it the way the shell does.
//
// What expands: `$(command)` and `` `command` `` (command substitution,
// nesting-aware for the former), `${NAME}` and `$NAME` (environment
// variables, from mep's own environment). A backslash before `$`, a
// backtick or another backslash escapes it, and nothing else is touched --
// quotes in particular are left exactly where they are, since a header
// argument's own quoting was already resolved by org_header_arg_value.

/**
 * @brief The callback org_expand_shell_substitutions runs a `$(...)`/backtick command through.
 * @param ctx The caller's context pointer.
 * @param command The command text between the delimiters, unexpanded.
 * @param out An empty Str to set to the command's standard output; whatever a failed command
 * produced is used as-is.
 */
typedef void (*OrgShellRunFn)(void *ctx, StrView command, Str *out);

/**
 * @brief Reports whether a header-argument value contains anything the shell expander would act on.
 * @param value The header argument's value.
 * @return True when a `$` or a backtick appears unescaped, i.e. when expanding could change the value.
 */
bool org_value_needs_shell_expansion(StrView value);

/**
 * @brief Expands command substitutions and environment variables in a header-argument value.
 * @param value The header argument's value, as org_header_arg_value produced it.
 * @param run Runs one command (trailing newlines are trimmed from its output and interior
 * newlines/tabs become spaces, so the result stays one line of words); NULL expands commands to nothing.
 * @param ctx Passed to `run`.
 * @param out Set to the value with every `$(...)`, backtick and `$NAME` replaced; escapes resolved.
 */
void org_expand_shell_substitutions(StrView value, OrgShellRunFn run, void *ctx, Str *out);

// --- Results blocks: what a finished run actually writes back ------------
//
// Org's `:results` value is up to four independent words plus `:wrap`,
// and only two of them (`table`, `graphics`) used to reach the writer.
// This turns the whole set into the literal lines that follow a
// `#+RESULTS:` keyword.
typedef struct OrgDocResultsOptions {
    // The four `:results` facets, as org_results_facet_value reads them.
    Str collection;  // "value" / "output" / ""
    Str type;        // "table" / "list" / "scalar" / "verbatim" / "file" / ""
    Str format;      // "raw" / "org" / "html" / "latex" / "code" / "pp" / "drawer" / "link" / "graphics" / ""
    Str handling;    // "replace" / "silent" / "append" / "prepend" / "none" / ""
    // `:wrap`'s value: the block word (plus any arguments) the results
    // are fenced in, e.g. "example" or "src html". Beats `:format`.
    Str wrap;
    // The block's own language, used as the fence language by
    // `:results code` when `:wrap` didn't name one.
    Str lang;
    // `:sep`'s value: the field separator a `:results table` run's output
    // is split on. "" auto-detects tab, then comma, the way it always did.
    Str sep;
    // `:colnames no` drops the `|---+---|` rule a table result otherwise
    // grows under its first row.
    bool colnames;
    // The output is already org markup that must not be fenced or
    // prefixed -- a `:file` block's own `[[file:...]]` link.
    bool file_link;
} OrgDocResultsOptions;

void org_results_options_init(OrgDocResultsOptions *o);
void org_results_options_free(OrgDocResultsOptions *o);

/**
 * @brief Reads the results options out of a block's header arguments.
 * @param args The block's merged header-args text.
 * @param lang The block's language tag, used as `:results code`'s fence language.
 * @param opts An initialized options struct, filled in with every facet defaulted to "" (org's own
 * "not written") rather than guessed.
 */
void org_results_options_from(StrView args, StrView lang, OrgDocResultsOptions *opts);

/**
 * @brief Turns a run's raw output lines into the lines written under `#+RESULTS:`.
 * @param out_lines The process's output, one line per entry.
 * @param n The number of lines.
 * @param opts The block's results options.
 * @param out Appended with the literal lines to insert after the `#+RESULTS:` keyword.
 */
void org_format_results_body(const StrView *out_lines, size_t n, const OrgDocResultsOptions *opts, StrList *out);

/**
 * @brief Reports whether a results body is raw org markup (inserted as-is) rather than a
 * plain `: ` example.
 * @param opts The block's results options.
 * @return True when org_format_results_body's output must not be re-fenced or re-prefixed by the caller.
 */
bool org_results_body_is_raw(const OrgDocResultsOptions *opts);

/**
 * @brief Formats output lines as an org table.
 * @param lines The raw output lines.
 * @param n The number of lines.
 * @param sep The field separator (`:sep`); "" auto-detects a tab, then a comma.
 * @param colnames True to write the `|---+---|` rule under the first row of a multi-row table.
 * @param out Appended with the table's lines, or `lines` unchanged when no separator could be found.
 */
void org_format_results_table(const StrView *lines, size_t n, StrView sep, bool colnames, StrList *out);

// --- Noweb references ----------------------------------------------------

/**
 * @brief Expands `<<name>>` noweb references in a block body.
 * @param body The block's body lines.
 * @param n The number of lines.
 * @param blocks Reference name -> the body text (a StrView value) that name resolves to (already
 * joined with newlines).
 * @param sep The separator `:noweb-sep` asks for between concatenated blocks; unused here
 * because `blocks` arrives pre-joined, kept so the caller's contract reads the same.
 * @param depth_limit How many levels of reference-inside-reference to follow before giving up.
 * @param out Appended with the expanded body. A reference on its own line has its indentation applied
 * to every expanded line, the way org does it; an unresolved reference is left exactly as written.
 */
void org_noweb_expand(const StrView *body, size_t n, const StrMap *blocks, StrView sep, int depth_limit, StrList *out);

/**
 * @brief Decides whether a `:noweb` value asks for expansion in a given context.
 * @param noweb The `:noweb` value as written, "" when unset (org's default is "no").
 * @param context "eval" for an interactive/export run, "tangle" for tangling.
 * @return True when references must be expanded in that context.
 */
bool org_noweb_expands_in(StrView noweb, StrView context);

// --- Block switches: `-n` / `+n` / `-r` / `-k` ---------------------------

// What a block's display switches ask for, read off its `#+begin_` line.
// (Plain data, one type for both languages.)
typedef struct OrgBlockSwitches {
    bool number MEP_DEFAULT(false);            // `-n` or `+n`
    bool continue_numbers MEP_DEFAULT(false);  // `+n`: keep counting from the previous block
    int start MEP_DEFAULT(1);                  // `-n 12` starts the count at 12
    bool strip_refs MEP_DEFAULT(true);         // `(ref:name)` labels are removed unless `-k` keeps them
} OrgBlockSwitches;

void org_block_switches_init(OrgBlockSwitches *sw);

/**
 * @brief Reads a `#+begin_...` line's display switches.
 * @param line The block's opening line.
 * @param sw Set to the switches; `number` false when the line carries neither `-n` nor `+n`.
 */
void org_parse_block_switches(StrView line, OrgBlockSwitches *sw);

/**
 * @brief Applies a block's display switches to its body.
 * @param body The block's body lines.
 * @param n The number of lines.
 * @param sw The switches read from its opening line.
 * @param counter In/out: the running line number `+n` continues from, advanced past this block.
 * @param out Appended with the body as it should be displayed: `(ref:name)` labels stripped unless
 * `-k`, and every line prefixed with a right-aligned number when `-n`/`+n` asked for one.
 */
void org_apply_block_switches(const StrView *body, size_t n, const OrgBlockSwitches *sw, int *counter, StrList *out);

// --- Tangling ------------------------------------------------------------

// The tangle-side header arguments, which decide what the written file
// looks like around each block's body rather than what it contains.
typedef struct OrgDocTangleOptions {
    Str shebang;    // `:shebang`, written as the file's first line
    Str mode;       // `:tangle-mode`, e.g. "o755"
    bool mkdirp;    // `:mkdirp yes`
    bool padline;   // `:padline no` packs blocks with no blank line between them
    Str comments;   // `:comments` -- "link"/"yes"/"org"/"both"/"noweb"
} OrgDocTangleOptions;

void org_tangle_options_init(OrgDocTangleOptions *o);
void org_tangle_options_free(OrgDocTangleOptions *o);

/**
 * @brief Reads the tangle options out of a block's header arguments.
 * @param args The block's merged header-args text.
 * @param opts An initialized options struct, filled in (org's own defaults for anything unwritten).
 */
void org_tangle_options_from(StrView args, OrgDocTangleOptions *opts);

/**
 * @brief Parses a `:tangle-mode` value into a filesystem mode.
 * @param mode The value as written ("o755", "#o755", "0755", "755").
 * @return The mode in octal, or -1 when the value isn't one org would accept.
 */
int org_parse_tangle_mode(StrView mode);

/**
 * @brief Renders the comment lines that precede or follow one tangled block.
 * @param comments The `:comments` value.
 * @param comment_prefix The target language's line-comment marker ("# ", "// ").
 * @param org_file The org file's name, for a `link` comment's back-reference.
 * @param name The block's `#+NAME:`, "" when it has none.
 * @param start_row The block's `#+begin_src` row, 1-based, for a `link` comment.
 * @param opening True for the comment that opens the block, false for the one that closes it.
 * @param out Appended with the comment lines, none when `:comments` asks for none.
 */
void org_tangle_comment(StrView comments, StrView comment_prefix, StrView org_file, StrView name, int start_row,
                        bool opening, StrList *out);

// --- `:exports` ----------------------------------------------------------

/**
 * @brief Reports whether an export includes a block's code.
 * @param exports The `:exports` value, "" when unset (org's default is "code").
 * @return True for "code"/"both"/"" , false for "results"/"none".
 */
bool org_exports_code(StrView exports);

/**
 * @brief Reports whether an export includes a block's results.
 * @param exports The `:exports` value, "" when unset.
 * @return True for "results"/"both", false for "code"/"none"/"".
 */
bool org_exports_results(StrView exports);

/**
 * @brief Finds the `#+RESULTS:` block already written under a src block.
 * @param lines The document's lines.
 * @param n The number of lines.
 * @param after_row The block's `#+end_src` row, 1-based; the results start on the row after it.
 * @param start Receives the `#+RESULTS:` row, 1-based.
 * @param end Receives the results' last row, 1-based (equal to `start` for a keyword with nothing under it).
 * @param raw_body True when the block writes an unquoted body (`:results raw`/`org`/`verbatim`), which carries no
 * per-line marker and so is read as an org paragraph -- up to the first blank line, keyword, or heading.
 * @return True when a results block follows the given row.
 */
bool org_find_results_block(const StrView *lines, size_t n, int after_row, int *start, int *end, bool raw_body);

/**
 * @brief Splices a formatted results block into a copy of a document.
 * @param lines The document's lines.
 * @param n The number of lines.
 * @param after_row The `#+end_src` row the results belong under, 1-based.
 * @param block The results block's lines, `#+RESULTS:` keyword included.
 * @param nblock The number of block lines.
 * @param handling The `:results` handling word ("replace", "append", "prepend", "none", "silent").
 * @param raw_body True when the block writes an unquoted body -- see org_find_results_block.
 * @param out Appended with the document with the results written; unchanged for a handling that writes nothing.
 */
void org_splice_results_block(const StrView *lines, size_t n, int after_row, const StrView *block, size_t nblock,
                              StrView handling, bool raw_body, StrList *out);

/**
 * @brief Applies every src block's `:exports` to a document, dropping what an export leaves out.
 * @param lines The document's lines, results blocks already spliced in.
 * @param n The number of lines.
 * @param out Appended with the document with each block's code and/or results removed as its
 * `:exports` asks. A block's affiliated keyword lines go with its code; `#+PROPERTY: header-args`
 * and the block's own `#+HEADER:` lines are both read, in org's precedence order.
 */
void org_apply_export_gates(const StrView *lines, size_t n, StrList *out);

// --- LaTeX/math fragments (the in-buffer preview's own scanner) ----------
//
// Every LaTeX fragment in an org (or .tex) buffer, for the math preview
// Editor::OrgLatexScanFragments drives: `#+BEGIN_LATEX`/`#+BEGIN_SRC latex`
// blocks, the display-math environments (`\begin{align}` and friends), and
// the four delimiter pairs `$..$`, `$$..$$`, `\(..\)`, `\[..\]`.
//
// A fragment is reported one of two ways, because mep's row renderer draws
// one buffer row as one run of text and can neither reflow it nor place a
// texture mid-row by itself:
//   - `blocks` -- the fragment occupies its rows *entirely* (nothing but
//     whitespace outside it on the first and last row), so the preview can
//     replace those rows with the rendered image.
//   - `inlines` -- the fragment shares a row with prose ("the value $x^2$
//     matters here"), so the image is drawn into the fragment's own columns
//     with the text around it sliding against it. A fragment that crosses a
//     line break has one `parts` entry per row it touches: the first part
//     is where the image goes, and the rest exist to be concealed, since
//     their source text is the same fragment's continuation.
//
// Multi-row fragments are bounded the way real org-mode bounds them: a
// fragment is an *object* inside one element, so it can never cross a blank
// line or a headline. That is also what keeps a document with one unbalanced
// `$$` in it from swallowing everything below it into a single image -- and
// it is why `$..$`, whose delimiter is by far the most ambiguous, is capped
// tighter still, at org's own one-embedded-newline limit.
typedef struct OrgDocLatexBlock {
    int start_row;  // 1-based
    int end_row;    // 1-based, inclusive
    Str body;       // the fragment's source, delimiters included
} OrgDocLatexBlock;

// One row's worth of an inline fragment's columns. Byte offsets used as
// columns, the same equivalence every decoration span in mep assumes.
// (Plain data, one type for both languages.)
typedef struct OrgLatexInlinePart {
    int row MEP_DEFAULT(0);        // 1-based
    int col_start MEP_DEFAULT(0);  // 1-based, inclusive
    int col_end MEP_DEFAULT(0);    // 1-based, exclusive
} OrgLatexInlinePart;

typedef struct OrgDocLatexInline {
    Str body;  // the fragment's source, delimiters and any newlines included
    ARRAY(OrgLatexInlinePart) parts;
} OrgDocLatexInline;

typedef struct OrgDocLatexFragments {
    ARRAY(OrgDocLatexBlock) blocks;
    ARRAY(OrgDocLatexInline) inlines;
} OrgDocLatexFragments;

void org_latex_fragments_free(OrgDocLatexFragments *f);

/**
 * @brief Scans a document for every LaTeX/math fragment the in-buffer preview can render.
 * @param lines The document's lines.
 * @param n The number of lines.
 * @param out An empty (zeroed) result, appended with the whole-row fragments and the
 * prose-embedded ones, each in document order.
 */
void org_latex_scan(const StrView *lines, size_t n, OrgDocLatexFragments *out);

// --- Literal (non-prose) regions ----------------------------------------
//
// Where an org document stops being prose and starts being code, output or
// markup arguments. Spell checking is the consumer that made this worth
// naming: a squiggle under every identifier in a `#+begin_src` block, or
// under `=Petal.Length=`, is noise no dictionary can fix, and the words in
// those places are not words.
//
// What counts as literal, in org's own terms:
//   - every row of a `src`, `example` or `export` block, its `#+begin_`/
//     `#+end_` rows included (those carry a language and header arguments).
//     A `quote`, `verse` or other block is prose and is *not* listed, which
//     is the whole reason this is a block-type test rather than a blanket
//     "anything fenced" one;
//   - a fixed-width row (`: ` ...), org's literal-output element, which is
//     the shape a `#+RESULTS:` block takes;
//   - an inline `=verbatim=` or `~code~` span, org's two code objects.
// Everything else -- including a `#+title:`/`#+caption:` line, which is
// prose that deserves checking -- is left alone.
// (Plain data, one type for both languages.)
typedef struct OrgLiteralSpan {
    int row MEP_DEFAULT(0);        // 1-based
    int col_start MEP_DEFAULT(0);  // 1-based, inclusive
    int col_end MEP_DEFAULT(0);    // 1-based, exclusive
} OrgLiteralSpan;

typedef ARRAY(OrgLiteralSpan) OrgLiteralSpanArray;

/**
 * @brief Finds every literal (non-prose) span in an org document.
 * @param lines The document's lines.
 * @param n The number of lines.
 * @param out Appended with the spans, in document order; a whole literal row is one span covering it.
 */
void org_literal_spans(const StrView *lines, size_t n, OrgLiteralSpanArray *out);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The old C++ names and std:: signatures for editor.cpp, main.cpp,
// lua_env.cpp and the rest, each a thin wrapper over the C above. The
// value structs keep their C++ shape (std::string/std::vector fields, the
// same defaults) and are converted at the boundary; the plain-data ones
// (OrgTableWrapPos, OrgImageLayout, OrgBlockSwitches, OrgLatexInlinePart,
// OrgLiteralSpan) are the C types themselves. See the C declarations above
// for what each function does.
#ifdef __cplusplus

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

// The outline's value types are the C structs themselves (see above).
using OrgTimestamp = OrgDocTimestamp;
using OrgHeadline = OrgDocHeadline;
using OrgOutline = OrgDocOutline;

inline void org_timestamp_copy_init_(OrgDocTimestamp *dst, const OrgDocTimestamp *src) {
    org_timestamp_init(dst);
    org_timestamp_copy(dst, src);
}

// Copying assigns through a temporary, so `o` may live inside *this.
#define MEP_ORG_VALUE_DEFINE(T, init, copy, free_)                                            \
    inline T::T() { init(this); }                                                             \
    inline T::T(const T &o) { copy(this, &o); }                                               \
    inline T::T(T &&o) noexcept {                                                             \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T));     \
        init(&o);                                                                             \
    }                                                                                         \
    inline T &T::operator=(const T &o) {                                                      \
        if (this != &o) {                                                                     \
            T tmp(o);                                                                         \
            *this = std::move(tmp);                                                           \
        }                                                                                     \
        return *this;                                                                         \
    }                                                                                         \
    inline T &T::operator=(T &&o) noexcept {                                                  \
        if (this != &o) {                                                                     \
            free_(this);                                                                      \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T)); \
            init(&o);                                                                         \
        }                                                                                     \
        return *this;                                                                         \
    }                                                                                         \
    inline T::~T() { free_(this); }

MEP_ORG_VALUE_DEFINE(OrgDocTimestamp, org_timestamp_init, org_timestamp_copy_init_, org_timestamp_free)
MEP_ORG_VALUE_DEFINE(OrgDocHeadline, org_headline_init, org_headline_copy, org_headline_free)
MEP_ORG_VALUE_DEFINE(OrgDocOutline, org_outline_init, org_outline_copy, org_outline_free)
MEP_ORG_VALUE_DEFINE(OrgDocHeaderArgSpec, org_header_arg_spec_init, org_header_arg_spec_copy, org_header_arg_spec_free)
MEP_ORG_VALUE_DEFINE(OrgDocLinkSpan, org_link_span_init, org_link_span_copy, org_link_span_free)
MEP_ORG_VALUE_DEFINE(OrgDocTableWrapLink, org_table_wrap_link_init, org_table_wrap_link_copy, org_table_wrap_link_free)
MEP_ORG_VALUE_DEFINE(OrgDocTableWrapLine, org_table_wrap_line_init, org_table_wrap_line_copy, org_table_wrap_line_free)
MEP_ORG_VALUE_DEFINE(OrgDocTableWrapRun, org_table_wrap_run_init, org_table_wrap_run_copy, org_table_wrap_run_free)
MEP_ORG_VALUE_DEFINE(OrgLspStatus, org_lsp_status_init, org_lsp_status_copy, org_lsp_status_free)
static_assert(sizeof(mep_cxx::ListField<OrgDocTableWrapLink>) == sizeof(OrgDocTableWrapLinkArray), "wrap link list layout");

static_assert(sizeof(OrgOptStrField) == sizeof(OrgDocOptStr), "OrgOptStrField must match OrgDocOptStr");
static_assert(sizeof(mep_cxx::ListField<OrgDocHeadline>) == sizeof(OrgDocHeadlineArray), "ListField must match OrgDocHeadlineArray");

struct OrgLinkSpanInfo {
    int col_start = 0;
    int col_end = 0;
    std::string target;
    std::string display;
    bool bracketed = false;  // see OrgDocLinkSpan
};

struct OrgTodoItem {
    bool done = false;    // classified against the file's TODO/DONE keyword split
    std::string text;     // the headline title (keyword, priority and tags stripped)
    int line = -1;        // 0-based index of the source headline line; -1 = not in the file yet
    int level = 1;        // headline depth, so the panel can indent subtasks
    std::string keyword;  // the headline's current keyword ("" for a not-yet-written item)
};

constexpr const char *kOrgArchiveTag = ORG_ARCHIVE_TAG;

struct OrgOpenClock {
    int line = -1;           // 0-based index of the open CLOCK line, -1 if none
    int headline_line = -1;  // 0-based index of the nearest headline above it (-1 if none)
    std::string start_ts;    // the bracketed start timestamp body
};

struct OrgTableCellLink {
    int start = 0;
    int end = 0;
    std::string target;      // "" for an emphasis span: styled, not followed
    bool concealed = false;  // see OrgDocTableCellLink::concealed
    std::string hl;
    bool bold = false, italic = false, underline = false, strike = false;
};

struct OrgCellEmphasisStyle {
    std::string hl;
    bool bold = false, italic = false, underline = false, strike = false;
};

struct OrgTableCells {
    bool is_sep = false;
    std::vector<std::string> cells;
    std::vector<std::vector<OrgTableCellLink>> links;  // see OrgDocTableCells::links
};

using OrgTableWrapLink = OrgDocTableWrapLink;
using OrgTableWrapLine = OrgDocTableWrapLine;

struct OrgTableWrapPlan {
    bool wrapped = false;                             // see OrgDocTableWrapPlan
    std::vector<int> col_widths;                      // content columns, excluding each cell's ` ` padding
    std::vector<std::vector<OrgTableWrapLine>> rows;  // per input row, the line(s) it draws as
};

using OrgTableWrapRun = OrgDocTableWrapRun;  // (the C record above)

constexpr int kOrgTableMinColWidth = ORG_TABLE_MIN_COL_WIDTH;
constexpr int kOrgImageLineWidthChars = ORG_IMAGE_LINE_WIDTH_CHARS;
constexpr float kOrgImageWidthFraction = ORG_IMAGE_WIDTH_FRACTION;
constexpr int kOrgImageMaxSlots = ORG_IMAGE_MAX_SLOTS;
constexpr int kOrgImageUnknownSlots = ORG_IMAGE_UNKNOWN_SLOTS;

enum class OrgLspState {
    kUnsupported = ORG_LSP_UNSUPPORTED,
    kIdle = ORG_LSP_IDLE,
    kStarting = ORG_LSP_STARTING,
    kReady = ORG_LSP_READY,
    kExited = ORG_LSP_EXITED,
};

// OrgLspStatus is the C record above.

enum class OrgLspStatusTone {
    kMuted = ORG_LSP_TONE_MUTED,
    kOk = ORG_LSP_TONE_OK,
    kWarn = ORG_LSP_TONE_WARN,
    kError = ORG_LSP_TONE_ERROR
};

enum class OrgBlockPlay {
    kHidden = ORG_BLOCK_PLAY_HIDDEN,
    kDisabled = ORG_BLOCK_PLAY_DISABLED,
    kReady = ORG_BLOCK_PLAY_READY,
};

struct OrgBlockPlayInput {
    bool is_src = false;
    bool closed = false;   // see OrgDocBlockPlayInput
    std::string lang;
    std::string eval_arg;
};

enum class OrgHeaderArgKind {
    kChoice = ORG_HEADER_ARG_CHOICE,
    kNumber = ORG_HEADER_ARG_NUMBER,
    kText = ORG_HEADER_ARG_TEXT,
    kSwitch = ORG_HEADER_ARG_SWITCH,
};

// The C record itself (pattern 2; see OrgDocHeaderArgSpec).
using OrgHeaderArgSpec = OrgDocHeaderArgSpec;

using OrgShellRunner = std::function<std::string(const std::string &command)>;

struct OrgResultsOptions {
    std::string collection;  // "value" / "output" / ""
    std::string type;        // "table" / "list" / "scalar" / "verbatim" / "file" / ""
    std::string format;      // "raw" / "org" / "html" / "latex" / "code" / "pp" / "drawer" / "link" / "graphics" / ""
    std::string handling;    // "replace" / "silent" / "append" / "prepend" / "none" / ""
    std::string wrap;        // see OrgDocResultsOptions
    std::string lang;
    std::string sep;
    bool colnames = true;
    bool file_link = false;
};

struct OrgTangleOptions {
    std::string shebang;    // `:shebang`, written as the file's first line
    std::string mode;       // `:tangle-mode`, e.g. "o755"
    bool mkdirp = false;    // `:mkdirp yes`
    bool padline = true;    // `:padline no` packs blocks with no blank line between them
    std::string comments;   // `:comments` -- "link"/"yes"/"org"/"both"/"noweb"
};

struct OrgLatexBlockFragment {
    int start_row = 0;  // 1-based
    int end_row = 0;    // 1-based, inclusive
    std::string body;   // the fragment's source, delimiters included
};

struct OrgLatexInlineFragment {
    std::string body;  // the fragment's source, delimiters and any newlines included
    std::vector<OrgLatexInlinePart> parts;
};

struct OrgLatexFragments {
    std::vector<OrgLatexBlockFragment> blocks;
    std::vector<OrgLatexInlineFragment> inlines;
};

namespace orgshim {

using mepc::sv;

inline std::string Take(Str &s) { return mepc::take_std(s); }
inline std::vector<std::string> TakeLines(StrList &l) {
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}

// A StrList copy of a std::vector<std::string> for the length of a call.
struct CList {
    StrList l;
    explicit CList(const std::vector<std::string> &v) : l(mepc::to_strlist(v)) {}
    ~CList() { strlist_free(&l); }
    CList(const CList &) = delete;
    CList &operator=(const CList &) = delete;
};

inline OrgTimestamp FromC(const OrgDocTimestamp &t) { return t; }

// The C timestamp a call takes (the same struct now).
struct CTimestamp {
    const OrgDocTimestamp &t;
    explicit CTimestamp(const OrgTimestamp &in) : t(in) {}
};

inline OrgOutline TakeOutline(OrgDocOutline &o) { return std::move(o); }

inline std::vector<OrgTableCellLink> TakeCellLinks(OrgDocTableCellLinkArray &a) {
    std::vector<OrgTableCellLink> out;
    out.reserve(a.len);
    for (size_t i = 0; i < a.len; i++) {
        const OrgDocTableCellLink &c = a.items[i];
        OrgTableCellLink l;
        l.start = c.start;
        l.end = c.end;
        l.target = mepc::to_std(c.target);
        l.concealed = c.concealed;
        l.hl = mepc::to_std(c.hl);
        l.bold = c.bold;
        l.italic = c.italic;
        l.underline = c.underline;
        l.strike = c.strike;
        out.push_back(std::move(l));
    }
    org_table_cell_links_free(&a);
    return out;
}

// C copies of C++ table rows for the length of a call.
struct CRows {
    std::vector<OrgDocTableCells> v;
    explicit CRows(const std::vector<OrgTableCells> &rows) : v(rows.size()) {
        for (size_t r = 0; r < rows.size(); r++) {
            OrgDocTableCells &c = v[r];
            c = OrgDocTableCells();
            c.is_sep = rows[r].is_sep;
            c.cells = mepc::to_strlist(rows[r].cells);
            const size_t nl = rows[r].links.size();
            c.links.items = static_cast<OrgDocTableCellLinkArray *>(calloc(nl ? nl : 1, sizeof(OrgDocTableCellLinkArray)));
            c.links.len = c.links.cap = nl;
            for (size_t k = 0; k < nl; k++) {
                const std::vector<OrgTableCellLink> &src = rows[r].links[k];
                OrgDocTableCellLinkArray &dst = c.links.items[k];
                dst.items = static_cast<OrgDocTableCellLink *>(calloc(src.empty() ? 1 : src.size(), sizeof(OrgDocTableCellLink)));
                dst.len = dst.cap = src.size();
                for (size_t q = 0; q < src.size(); q++) {
                    OrgDocTableCellLink &d = dst.items[q];
                    d.start = src[q].start;
                    d.end = src[q].end;
                    d.target = str_from(sv(src[q].target));
                    d.concealed = src[q].concealed;
                    d.hl = str_from(sv(src[q].hl));
                    d.bold = src[q].bold;
                    d.italic = src[q].italic;
                    d.underline = src[q].underline;
                    d.strike = src[q].strike;
                }
            }
        }
    }
    ~CRows() {
        for (OrgDocTableCells &c : v) org_table_cells_free(&c);
    }
    CRows(const CRows &) = delete;
    CRows &operator=(const CRows &) = delete;
};

inline std::vector<OrgTableWrapLine> TakeWrapLines(OrgDocTableWrapLineArray &a) {
    std::vector<OrgTableWrapLine> out(a.len);
    // (Moved out: each C line's storage goes to its C++ slot.)
    for (size_t i = 0; i < a.len; i++) {
        std::memcpy(static_cast<void *>(&out[i]), static_cast<const void *>(&a.items[i]), sizeof(OrgDocTableWrapLine));
        org_table_wrap_line_init(&a.items[i]);
    }
    org_table_wrap_lines_free(&a);
    return out;
}

inline OrgDocLspStatus ToC(const OrgLspStatus &st) { return org_lsp_status_view(&st); }

inline OrgDocBlockPlayInput ToC(const OrgBlockPlayInput &in) {
    OrgDocBlockPlayInput c;
    c.is_src = in.is_src;
    c.closed = in.closed;
    c.lang = sv(in.lang);
    c.eval_arg = sv(in.eval_arg);
    return c;
}

// A C copy of C++ results options for the length of a call.
struct CResults {
    OrgDocResultsOptions o;
    explicit CResults(const OrgResultsOptions &in) {
        org_results_options_init(&o);
        o.collection = str_from(sv(in.collection));
        o.type = str_from(sv(in.type));
        o.format = str_from(sv(in.format));
        o.handling = str_from(sv(in.handling));
        o.wrap = str_from(sv(in.wrap));
        o.lang = str_from(sv(in.lang));
        o.sep = str_from(sv(in.sep));
        o.colnames = in.colnames;
        o.file_link = in.file_link;
    }
    ~CResults() { org_results_options_free(&o); }
    CResults(const CResults &) = delete;
    CResults &operator=(const CResults &) = delete;
};

/** @brief Trampoline: runs a std::function OrgShellRunner as an OrgShellRunFn. */
inline void RunShell(void *ctx, StrView command, Str *out) {
    const OrgShellRunner &run = *static_cast<const OrgShellRunner *>(ctx);
    const std::string got = run(mepc::to_std(command));
    str_set(out, sv(got));
}

}  // namespace orgshim

inline int OrgHeadlineLevel(const std::string &line) { return org_headline_level(mepc::sv(line)); }
inline int OrgHeadlineStarHideLen(const std::string &line) { return org_headline_star_hide_len(mepc::sv(line)); }
inline int OrgHeadlineStarIndentCols(const std::string &line) { return org_headline_star_indent_cols(mepc::sv(line)); }
inline bool OrgEmphasisPreOk(char c) { return org_emphasis_pre_ok(c); }
inline bool OrgEmphasisPostOk(char c) { return org_emphasis_post_ok(c); }
inline bool OrgEmphasisBorderBlank(char c) { return org_emphasis_border_blank(c); }

inline std::vector<OrgLinkSpanInfo> ScanOrgLinkSpans(const std::string &line) {
    OrgDocLinkSpanArray spans = ARRAY_INIT;
    org_scan_link_spans(mepc::sv(line), &spans);
    std::vector<OrgLinkSpanInfo> out;
    out.reserve(spans.len);
    for (size_t i = 0; i < spans.len; i++) {
        OrgLinkSpanInfo sp;
        sp.col_start = spans.items[i].col_start;
        sp.col_end = spans.items[i].col_end;
        sp.target = spans.items[i].target.str();
        sp.display = spans.items[i].display.str();
        sp.bracketed = spans.items[i].bracketed;
        out.push_back(std::move(sp));
    }
    org_link_spans_free(&spans);
    return out;
}

template <class Lines = std::vector<std::string>>
inline OrgOutline ParseOrgOutline(const Lines &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgDocOutline o;
    org_outline_init(&o);
    org_parse_outline(v.data(), v.size(), &o);
    return orgshim::TakeOutline(o);
}

inline std::string RewriteHeadlineKeyword(const std::string &headline_line, const std::string &new_keyword,
                                          const std::vector<std::string> &todo_keywords,
                                          const std::vector<std::string> &done_keywords) {
    orgshim::CList todo(todo_keywords), done(done_keywords);
    Str out = STR_INIT;
    org_rewrite_headline_keyword(mepc::sv(headline_line), mepc::sv(new_keyword), &todo.l, &done.l, &out);
    return orgshim::Take(out);
}

inline std::string RewriteTimestampInLine(const std::string &planning_line, bool is_deadline,
                                          const OrgTimestamp &new_ts) {
    orgshim::CTimestamp ts(new_ts);
    Str out = STR_INIT;
    org_rewrite_timestamp_in_line(mepc::sv(planning_line), is_deadline, &ts.t, &out);
    return orgshim::Take(out);
}

inline OrgTimestamp ShiftTimestamp(const OrgTimestamp &ts, int delta_days) {
    orgshim::CTimestamp in(ts);
    OrgDocTimestamp out;
    org_timestamp_init(&out);
    org_shift_timestamp(&in.t, delta_days, &out);
    OrgTimestamp r = orgshim::FromC(out);
    org_timestamp_free(&out);
    return r;
}

inline std::string FormatOrgTimestamp(const OrgTimestamp &ts) {
    orgshim::CTimestamp in(ts);
    Str out = STR_INIT;
    org_format_timestamp(&in.t, &out);
    return orgshim::Take(out);
}

inline std::string FormatHeadlineLine(int level, const std::string &todo_keyword, char priority,
                                      const std::string &title, const std::vector<std::string> &tags) {
    orgshim::CList t(tags);
    Str out = STR_INIT;
    org_format_headline_line(level, mepc::sv(todo_keyword), priority, mepc::sv(title), &t.l, &out);
    return orgshim::Take(out);
}

inline long long OrgDayNumber(int year, int month, int day) { return org_day_number(year, month, day); }
inline void OrgDateFromDayNumber(long long day_number, int &year, int &month, int &day) {
    org_date_from_day_number(day_number, &year, &month, &day);
}

template <class Lines = std::vector<std::string>>
inline int FindOrgTodoLineIndex(const Lines &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    return org_find_todo_line_index(v.data(), v.size());
}

inline std::string FormatTodoLine(const std::vector<std::string> &todo_keywords,
                                  const std::vector<std::string> &done_keywords) {
    orgshim::CList todo(todo_keywords), done(done_keywords);
    Str out = STR_INIT;
    org_format_todo_line(&todo.l, &done.l, &out);
    return orgshim::Take(out);
}

template <class Lines = std::vector<std::string>>
inline std::vector<OrgTodoItem> OrgTodoListItems(const Lines &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgDocTodoItemArray items = ARRAY_INIT;
    org_todo_list_items(v.data(), v.size(), &items);
    std::vector<OrgTodoItem> out;
    out.reserve(items.len);
    for (size_t i = 0; i < items.len; i++) {
        OrgTodoItem it;
        it.done = items.items[i].done;
        it.text = mepc::to_std(items.items[i].text);
        it.line = items.items[i].line;
        it.level = items.items[i].level;
        it.keyword = mepc::to_std(items.items[i].keyword);
        out.push_back(std::move(it));
    }
    org_todo_items_free(&items);
    return out;
}

inline std::vector<std::string> OrgTodoListApply(const std::vector<std::string> &lines,
                                                 const std::vector<OrgTodoItem> &items) {
    const std::vector<StrView> v = mepc::views(lines);
    std::vector<OrgDocTodoItem> c(items.size());
    for (size_t i = 0; i < items.size(); i++) {
        org_todo_item_init(&c[i]);
        c[i].done = items[i].done;
        c[i].text = str_from(mepc::sv(items[i].text));
        c[i].line = items[i].line;
        c[i].level = items[i].level;
        c[i].keyword = str_from(mepc::sv(items[i].keyword));
    }
    StrList out = STRLIST_INIT;
    org_todo_list_apply(v.data(), v.size(), c.data(), c.size(), &out);
    for (OrgDocTodoItem &it : c) org_todo_item_free(&it);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgTodoListRetitle(const std::vector<std::string> &lines, int line,
                                                   const std::string &new_title) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_todo_list_retitle(v.data(), v.size(), line, mepc::sv(new_title), &out);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgTodoListArchive(const std::vector<std::string> &lines, int line) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_todo_list_archive(v.data(), v.size(), line, &out);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgTodoListMove(const std::vector<std::string> &lines, int line, int delta,
                                                int *new_line) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_todo_list_move(v.data(), v.size(), line, delta, new_line, &out);
    return orgshim::TakeLines(out);
}

inline bool OrgMatchOpenClockLine(const std::string &line, std::string *start_ts) {
    mepc::OwnedStr ts;
    const bool ok = org_match_open_clock_line(mepc::sv(line), start_ts ? ts.get() : nullptr);
    if (ok && start_ts) *start_ts = ts.str();
    return ok;
}

inline bool OrgParseClockTimestamp(const std::string &s, int *y, int *mo, int *d, int *hh, int *mm) {
    return org_parse_clock_timestamp(mepc::sv(s), y, mo, d, hh, mm);
}

inline OrgOpenClock OrgFindOpenClock(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgDocOpenClock c;
    org_open_clock_init(&c);
    org_find_open_clock(v.data(), v.size(), &c);
    OrgOpenClock out;
    out.line = c.line;
    out.headline_line = c.headline_line;
    out.start_ts = orgshim::Take(c.start_ts);
    return out;
}

inline std::string OrgTableCellDisplayText(const std::string &cell, bool conceal,
                                           std::vector<OrgTableCellLink> *links,
                                           const OrgCellEmphasisStyle *emphasis = nullptr) {
    OrgDocCellEmphasisStyle em[6];
    if (emphasis) {
        for (int k = 0; k < 6; k++) {
            em[k].hl = mepc::sv(emphasis[k].hl);
            em[k].bold = emphasis[k].bold;
            em[k].italic = emphasis[k].italic;
            em[k].underline = emphasis[k].underline;
            em[k].strike = emphasis[k].strike;
        }
    }
    OrgDocTableCellLinkArray cl = ARRAY_INIT;
    Str out = STR_INIT;
    org_table_cell_display_text(mepc::sv(cell), conceal, links ? &cl : nullptr, emphasis ? em : nullptr, &out);
    if (links) *links = orgshim::TakeCellLinks(cl);
    return orgshim::Take(out);
}

inline std::vector<OrgTableWrapLine> LayoutOrgTableRow(const OrgTableCells &row, const std::vector<int> &widths,
                                                       int indent,
                                                       std::vector<std::vector<OrgTableWrapPos>> *cell_pos = nullptr) {
    orgshim::CRows r(std::vector<OrgTableCells>{row});
    OrgDocTableWrapLineArray lines = ARRAY_INIT;
    OrgDocTableWrapPosLists pos = ARRAY_INIT;
    org_layout_table_row(&r.v[0], widths.data(), widths.size(), indent, &lines, cell_pos ? &pos : nullptr);
    if (cell_pos) {
        cell_pos->assign(pos.len, {});
        for (size_t c = 0; c < pos.len; c++) {
            (*cell_pos)[c].assign(pos.items[c].items, pos.items[c].items + pos.items[c].len);
        }
        org_table_wrap_pos_lists_free(&pos);
    }
    return orgshim::TakeWrapLines(lines);
}

inline int OrgTableDisplayWidth(const std::string &s) { return org_table_display_width(mepc::sv(s)); }

inline std::vector<std::string> OrgTableWrapCell(const std::string &text, int width) {
    StrList out = STRLIST_INIT;
    org_table_wrap_cell(mepc::sv(text), width, &out);
    return orgshim::TakeLines(out);
}

inline OrgTableWrapPlan PlanOrgTableWrap(const std::vector<OrgTableCells> &rows, int budget, int indent) {
    orgshim::CRows r(rows);
    OrgDocTableWrapPlan p = OrgDocTableWrapPlan();
    org_plan_table_wrap(r.v.data(), r.v.size(), budget, indent, &p);
    OrgTableWrapPlan out;
    out.wrapped = p.wrapped;
    out.col_widths.assign(p.col_widths.items, p.col_widths.items + p.col_widths.len);
    out.rows.reserve(p.rows.len);
    for (size_t i = 0; i < p.rows.len; i++) out.rows.push_back(orgshim::TakeWrapLines(p.rows.items[i]));
    org_table_wrap_plan_free(&p);
    return out;
}

inline std::vector<std::string> OrgClockStartLines(const std::vector<std::string> &lines, int headline_line,
                                                   const std::string &now_ts) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_clock_start_lines(v.data(), v.size(), headline_line, mepc::sv(now_ts), &out);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgClockStopLines(const std::vector<std::string> &lines, const std::string &now_ts,
                                                  int *minutes) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_clock_stop_lines(v.data(), v.size(), mepc::sv(now_ts), minutes, &out);
    return orgshim::TakeLines(out);
}

inline OrgImageLayout OrgImageLayoutFor(int px_w, int px_h, float char_width, float line_height, int avail_cols,
                                        int text_cols) {
    OrgImageLayout out;
    org_image_layout_for(px_w, px_h, char_width, line_height, avail_cols, text_cols, &out);
    return out;
}

inline std::string FormatOrgLspStatus(const OrgLspStatus &st) {
    const OrgDocLspStatus c = orgshim::ToC(st);
    Str out = STR_INIT;
    org_format_lsp_status(&c, &out);
    return orgshim::Take(out);
}

inline OrgLspStatusTone OrgLspStatusToneOf(const OrgLspStatus &st) {
    const OrgDocLspStatus c = orgshim::ToC(st);
    return static_cast<OrgLspStatusTone>(org_lsp_status_tone_of(&c));
}

inline OrgLspState OrgLspStateFromName(const std::string &name) {
    return static_cast<OrgLspState>(org_lsp_state_from_name(mepc::sv(name)));
}

inline OrgBlockPlay OrgBlockPlayFor(const OrgBlockPlayInput &in) {
    const OrgDocBlockPlayInput c = orgshim::ToC(in);
    return static_cast<OrgBlockPlay>(org_block_play_for(&c));
}

inline std::string OrgBlockPlayHint(const OrgBlockPlayInput &in) {
    const OrgDocBlockPlayInput c = orgshim::ToC(in);
    Str out = STR_INIT;
    org_block_play_hint(&c, &out);
    return orgshim::Take(out);
}

inline bool OrgBlockHasSettings(const std::string &block_kind) { return org_block_has_settings(mepc::sv(block_kind)); }

inline std::vector<OrgHeaderArgSpec> OrgHeaderArgSpecsFor(const std::string &block_kind, const std::string &lang) {
    OrgDocHeaderArgSpecArray specs = ARRAY_INIT;
    org_header_arg_specs_for(mepc::sv(block_kind), mepc::sv(lang), &specs);
    std::vector<OrgHeaderArgSpec> out(specs.len);
    for (size_t i = 0; i < specs.len; i++) {  // (moved: each C spec is left empty)
        out[i] = std::move(specs.items[i]);
    }
    org_header_arg_specs_free(&specs);
    return out;
}

inline std::string OrgResultsFacetOf(const std::string &word) { return org_results_facet_of(mepc::sv(word)); }

inline std::string OrgResultsFacetValue(const std::string &results, const std::string &facet) {
    Str out = STR_INIT;
    org_results_facet_value(mepc::sv(results), mepc::sv(facet), &out);
    return orgshim::Take(out);
}

inline std::string OrgResultsWithFacet(const std::string &results, const std::string &facet, const std::string &word) {
    Str out = STR_INIT;
    org_results_with_facet(mepc::sv(results), mepc::sv(facet), mepc::sv(word), &out);
    return orgshim::Take(out);
}

inline bool OrgSettingsFilterMatch(const std::string &haystack, const std::string &needle) {
    return org_settings_filter_match(mepc::sv(haystack), mepc::sv(needle));
}

inline std::string OrgQuoteHeaderArgValue(const std::string &value) {
    Str out = STR_INIT;
    org_quote_header_arg_value(mepc::sv(value), &out);
    return orgshim::Take(out);
}

inline std::string OrgFormatHeaderArgNumber(double v) {
    Str out = STR_INIT;
    org_format_header_arg_number(v, &out);
    return orgshim::Take(out);
}

inline std::string OrgStepHeaderArgNumber(const OrgHeaderArgSpec &spec, const std::string &value, int direction) {
    Str out = STR_INIT;
    org_step_header_arg_number(&spec, mepc::sv(value), direction, &out);
    return orgshim::Take(out);
}

inline std::string OrgSetHeaderArgOnLine(const std::string &line, const std::string &key, const std::string &value) {
    Str out = STR_INIT;
    org_set_header_arg_on_line(mepc::sv(line), mepc::sv(key), mepc::sv(value), &out);
    return orgshim::Take(out);
}

inline bool OrgBlockLineHasSwitch(const std::string &line, const std::string &sw) {
    return org_block_line_has_switch(mepc::sv(line), mepc::sv(sw));
}

inline std::string OrgSetBlockSwitchOnLine(const std::string &line, const std::string &sw, bool on) {
    Str out = STR_INIT;
    org_set_block_switch_on_line(mepc::sv(line), mepc::sv(sw), on, &out);
    return orgshim::Take(out);
}

inline std::string OrgHeaderArgValue(const std::string &args, const std::string &key) {
    Str out = STR_INIT;
    org_header_arg_value(mepc::sv(args), mepc::sv(key), &out);
    return orgshim::Take(out);
}

inline bool OrgHeaderArgPresent(const std::string &args, const std::string &key) {
    return org_header_arg_present(mepc::sv(args), mepc::sv(key));
}

inline std::vector<std::pair<std::string, std::string>> OrgHeaderArgPairs(const std::string &args) {
    StrList keys = STRLIST_INIT, values = STRLIST_INIT;
    org_header_arg_pairs(mepc::sv(args), &keys, &values);
    std::vector<std::pair<std::string, std::string>> out;
    out.reserve(keys.len);
    for (size_t i = 0; i < keys.len; i++) out.emplace_back(mepc::to_std(keys.items[i]), mepc::to_std(values.items[i]));
    strlist_free(&keys);
    strlist_free(&values);
    return out;
}

inline std::string OrgMergeHeaderArgs(const std::vector<std::string> &layers) {
    const std::vector<StrView> v = mepc::views(layers);
    Str out = STR_INIT;
    org_merge_header_args(v.data(), v.size(), &out);
    return orgshim::Take(out);
}

inline bool OrgValueNeedsShellExpansion(const std::string &value) {
    return org_value_needs_shell_expansion(mepc::sv(value));
}

inline std::string OrgExpandShellSubstitutions(const std::string &value, const OrgShellRunner &run) {
    Str out = STR_INIT;
    org_expand_shell_substitutions(mepc::sv(value), run ? orgshim::RunShell : nullptr,
                                   const_cast<OrgShellRunner *>(&run), &out);
    return orgshim::Take(out);
}

inline OrgResultsOptions OrgResultsOptionsFrom(const std::string &args, const std::string &lang) {
    OrgDocResultsOptions c;
    org_results_options_init(&c);
    org_results_options_from(mepc::sv(args), mepc::sv(lang), &c);
    OrgResultsOptions o;
    o.collection = mepc::to_std(c.collection);
    o.type = mepc::to_std(c.type);
    o.format = mepc::to_std(c.format);
    o.handling = mepc::to_std(c.handling);
    o.wrap = mepc::to_std(c.wrap);
    o.lang = mepc::to_std(c.lang);
    o.sep = mepc::to_std(c.sep);
    o.colnames = c.colnames;
    o.file_link = c.file_link;
    org_results_options_free(&c);
    return o;
}

inline std::vector<std::string> OrgFormatResultsBody(const std::vector<std::string> &out_lines,
                                                     const OrgResultsOptions &opts) {
    const std::vector<StrView> v = mepc::views(out_lines);
    orgshim::CResults c(opts);
    StrList out = STRLIST_INIT;
    org_format_results_body(v.data(), v.size(), &c.o, &out);
    return orgshim::TakeLines(out);
}

inline bool OrgResultsBodyIsRaw(const OrgResultsOptions &opts) {
    orgshim::CResults c(opts);
    return org_results_body_is_raw(&c.o);
}

inline std::vector<std::string> OrgFormatResultsTable(const std::vector<std::string> &lines, const std::string &sep,
                                                      bool colnames) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_format_results_table(v.data(), v.size(), mepc::sv(sep), colnames, &out);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgNowebExpand(const std::vector<std::string> &body,
                                               const std::map<std::string, std::string> &blocks,
                                               const std::string &sep, int depth_limit) {
    const std::vector<StrView> v = mepc::views(body);
    StrMap m;
    strmap_init(&m, sizeof(StrView));
    for (const auto &kv : blocks) *static_cast<StrView *>(strmap_put(&m, mepc::sv(kv.first), nullptr)) = mepc::sv(kv.second);
    StrList out = STRLIST_INIT;
    org_noweb_expand(v.data(), v.size(), &m, mepc::sv(sep), depth_limit, &out);
    strmap_free(&m);
    return orgshim::TakeLines(out);
}

inline bool OrgNowebExpandsIn(const std::string &noweb, const std::string &context) {
    return org_noweb_expands_in(mepc::sv(noweb), mepc::sv(context));
}

inline OrgBlockSwitches OrgParseBlockSwitches(const std::string &line) {
    OrgBlockSwitches sw;
    org_parse_block_switches(mepc::sv(line), &sw);
    return sw;
}

inline std::vector<std::string> OrgApplyBlockSwitches(const std::vector<std::string> &body,
                                                      const OrgBlockSwitches &sw, int *counter) {
    const std::vector<StrView> v = mepc::views(body);
    StrList out = STRLIST_INIT;
    org_apply_block_switches(v.data(), v.size(), &sw, counter, &out);
    return orgshim::TakeLines(out);
}

inline OrgTangleOptions OrgTangleOptionsFrom(const std::string &args) {
    OrgDocTangleOptions c;
    org_tangle_options_init(&c);
    org_tangle_options_from(mepc::sv(args), &c);
    OrgTangleOptions o;
    o.shebang = mepc::to_std(c.shebang);
    o.mode = mepc::to_std(c.mode);
    o.mkdirp = c.mkdirp;
    o.padline = c.padline;
    o.comments = mepc::to_std(c.comments);
    org_tangle_options_free(&c);
    return o;
}

inline int OrgParseTangleMode(const std::string &mode) { return org_parse_tangle_mode(mepc::sv(mode)); }

inline std::vector<std::string> OrgTangleComment(const std::string &comments, const std::string &comment_prefix,
                                                 const std::string &org_file, const std::string &name, int start_row,
                                                 bool opening) {
    StrList out = STRLIST_INIT;
    org_tangle_comment(mepc::sv(comments), mepc::sv(comment_prefix), mepc::sv(org_file), mepc::sv(name), start_row,
                       opening, &out);
    return orgshim::TakeLines(out);
}

inline bool OrgExportsCode(const std::string &exports) { return org_exports_code(mepc::sv(exports)); }
inline bool OrgExportsResults(const std::string &exports) { return org_exports_results(mepc::sv(exports)); }

inline bool OrgFindResultsBlock(const std::vector<std::string> &lines, int after_row, int *start, int *end,
                                bool raw_body = false) {
    const std::vector<StrView> v = mepc::views(lines);
    return org_find_results_block(v.data(), v.size(), after_row, start, end, raw_body);
}

inline std::vector<std::string> OrgSpliceResultsBlock(const std::vector<std::string> &lines, int after_row,
                                                      const std::vector<std::string> &block,
                                                      const std::string &handling, bool raw_body = false) {
    const std::vector<StrView> v = mepc::views(lines);
    const std::vector<StrView> b = mepc::views(block);
    StrList out = STRLIST_INIT;
    org_splice_results_block(v.data(), v.size(), after_row, b.data(), b.size(), mepc::sv(handling), raw_body, &out);
    return orgshim::TakeLines(out);
}

inline std::vector<std::string> OrgApplyExportGates(const std::vector<std::string> &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    StrList out = STRLIST_INIT;
    org_apply_export_gates(v.data(), v.size(), &out);
    return orgshim::TakeLines(out);
}

template <class Lines = std::vector<std::string>>
inline OrgLatexFragments OrgLatexScan(const Lines &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgDocLatexFragments f = OrgDocLatexFragments();
    org_latex_scan(v.data(), v.size(), &f);
    OrgLatexFragments out;
    out.blocks.reserve(f.blocks.len);
    for (size_t i = 0; i < f.blocks.len; i++) {
        out.blocks.push_back({f.blocks.items[i].start_row, f.blocks.items[i].end_row,
                              mepc::to_std(f.blocks.items[i].body)});
    }
    out.inlines.reserve(f.inlines.len);
    for (size_t i = 0; i < f.inlines.len; i++) {
        OrgLatexInlineFragment frag;
        frag.body = mepc::to_std(f.inlines.items[i].body);
        frag.parts.assign(f.inlines.items[i].parts.items, f.inlines.items[i].parts.items + f.inlines.items[i].parts.len);
        out.inlines.push_back(std::move(frag));
    }
    org_latex_fragments_free(&f);
    return out;
}

template <class Lines = std::vector<std::string>>
inline std::vector<OrgLiteralSpan> OrgLiteralSpans(const Lines &lines) {
    const std::vector<StrView> v = mepc::views(lines);
    OrgLiteralSpanArray spans = ARRAY_INIT;
    org_literal_spans(v.data(), v.size(), &spans);
    std::vector<OrgLiteralSpan> out(spans.items, spans.items + spans.len);
    array_free(&spans);
    return out;
}

#endif  // __cplusplus

#endif  // MEP_ORG_DOC_H
