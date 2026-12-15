#ifndef MEP_MEPML_DOC_INTERNAL_H
#define MEP_MEPML_DOC_INTERNAL_H

// Shared by the C files mepml_doc.h's implementation is split into
// (mepml_doc.c, mepml_doc_parse.c, mepml_doc_files.c,
// mepml_doc_highlight.c, mepml_doc_style.c, mepml_doc_html.c,
// mepml_doc_present.c): the small text helpers they all use. Not for
// anything else. Defined in mepml_doc.c.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "mepml_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

// (Inline: the parsers call these per character. The checker compiles
// this header as C++ too, where C casts warn.)
#ifdef __cplusplus
#define MEPML__CAST(T, x) static_cast<T>(x)
#else
#define MEPML__CAST(T, x) ((T)(x))
#endif
static inline bool mepml__is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static inline bool mepml__is_digit(char c) { return c >= '0' && c <= '9'; }
// ASCII letters.
static inline bool mepml__is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static inline bool mepml__is_upper(char c) { return c >= 'A' && c <= 'Z'; }

// (int) s.len
static inline int mepml__len(StrView s) { return MEPML__CAST(int, s.len); }
// s[i], or '\0' outside the string.
static inline char mepml__at(StrView s, int i) { return (i >= 0 && i < mepml__len(s)) ? s.ptr[i] : '\0'; }
// s[b, e) clamped to the string; empty when e <= b.
static inline StrView mepml__sub(StrView s, int b, int e) {
    if (b < 0) b = 0;
    if (e > mepml__len(s)) e = mepml__len(s);
    if (e <= b) return sv_make("", 0);
    return sv_make(s.ptr + b, MEPML__CAST(size_t, e - b));
}
// Whether s holds `lit` from i on.
static inline bool mepml__starts_at(StrView s, int i, const char *lit) {
    for (int k = 0; lit[k]; ++k)
        if (mepml__at(s, i + k) != lit[k]) return false;
    return true;
}
// Without leading and trailing mepml__is_space.
static inline StrView mepml__trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && mepml__is_space(s.ptr[b])) ++b;
    while (e > b && mepml__is_space(s.ptr[e - 1])) --e;
    return sv_make(s.ptr ? s.ptr + b : "", e - b);
}
// Leading spaces and tabs.
int mepml__indent(StrView s);
// ASCII-lowercased (tolower in the C locale), appended to *out.
void mepml__lower(StrView s, Str *out);
// Whether `s` lowercased is `lower` (which is lowercase already).
bool mepml__lower_eq(StrView s, const char *lower);

// A code block's `name=` option as written ("" when it has none; the last
// one wins). Points into the block.
StrView mepml__option_text(const MepmlBlock *b, const char *name);
// ```{html, results=web}: the block is a web page, shown live (in the
// editor, a browser window in its results; in an HTML export, an iframe).
bool mepml__is_web_page(const MepmlBlock *b);
// Its height in an export: height= pixels, else rows= text rows (20).
int mepml__web_page_height(const MepmlBlock *b);

// Reads a `{...}` or `(...)` group starting at s[i] == '{' or '(',
// balancing nested braces (or parentheses) and honouring backslash escapes.
// Returns the index just past the closing brace (content is [i+1, ret-1)),
// or -1 if unbalanced before `limit`. `brace_values`: inside a `(...)`
// group, `{...}` groups are skipped whole.
int mepml__read_group(StrView s, int i, int limit, bool brace_values);
// The top-level commas of the `(...)` group over [b, e) (its content, less
// the parentheses), at most `max` of them, appended to *out: `\fs(12, text,
// more)` splits once, so the text after the first comma may hold commas
// of its own.
void mepml__arg_commas(StrView s, int b, int e, size_t max, MepmlInts *out);
// Unescapes a `"quoted"` string's body (the trimmed text when it is not
// quoted), appended to *out.
void mepml__unquote(StrView raw, Str *out);
// `name = value`: false when there is no `=` or no name. *opt is
// initialized; its name and value are replaced.
bool mepml__parse_assignment(StrView s, MepmlOption *opt);
// Splits `a=1, b="x, y", c` on top-level commas (quotes respected), each
// piece trimmed, appended to *out.
void mepml__split_options(StrView s, StrList *out);

// How many cells mepml_table_cells finds on the line (mepml_doc_files.c).
size_t mepml__table_cell_count(StrView s);

// The inline parser (mepml_doc.c) over s[b, e) of a longer text -- it
// looks at the bytes around the range (a comment's `//` needs a blank
// before it) -- footnotes numbered from *footnotes (NULL for none); the
// inlines are appended to *out, their offsets into all of `s`.
void mepml__parse_range(StrView s, int b, int e, int *footnotes, MepmlInlines *out);
// Names mepml itself gives a meaning after `\`: the inline commands, the
// directives and the command machinery (and every box kind).
bool mepml__is_builtin_command_name(StrView name);
// Any other non-empty name: a call of a user command (or \when / \otherwise).
bool mepml__is_user_command_name(StrView name);

// The block parser alone (mepml_doc_parse.c): what mepml_parse is
// before mepml__finish -- no command table, cite order or footnote
// numbers yet. *out is initialized by the caller (as for mepml_parse).
// (mepml_parse_with_imports expands the
// imports between the two.)
void mepml__parse_raw(const StrView *lines, size_t n, bool preserve_citation_fields, MepmlDocument *out);
// The document-wide pass mepml_parse ends with (mepml_doc_parse.c): the
// commands, footnote numbers, cite order and the diagnostics about them.
void mepml__finish(MepmlDocument *doc);

#ifdef __cplusplus
}
#endif

#endif  // MEP_MEPML_DOC_INTERNAL_H
