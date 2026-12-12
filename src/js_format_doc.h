#ifndef MEP_JS_FORMAT_DOC_H
#define MEP_JS_FORMAT_DOC_H

// The document IR and line printer behind mep's JavaScript formatter: a
// port of Prettier 3.6.2's src/document (builders.js, utils.js, printer.js;
// MIT, James Long and contributors). Same doc kinds, same propagateBreaks,
// same fits()/printDocToString decisions, so a doc built the way Prettier's
// estree printer builds it prints to the same bytes.
//
// Representation. A JsfDoc is an arena node; the JavaScript "" doc is NULL
// (so `!doc` means what it means in Prettier), and the shared singletons
// (line, softline, hardline, ...) are compared by address the way Prettier
// compares them with ===. Arrays are JSF_DOC_ARRAY nodes; code that needs
// to edit a parts list before it becomes a doc uses a JsfParts.
//
// Budget. Every allocation counts; past the limit the arena sets
// `exceeded` (Prettier's port threw BudgetExceeded) and keeps allocating,
// so the caller can finish its frame safely; the printer stops printing
// once it sees the flag and the formatter refuses the input.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JsfDocKind {
    JSF_DOC_STRING,
    JSF_DOC_ARRAY,
    JSF_DOC_INDENT,
    JSF_DOC_ALIGN,
    JSF_DOC_GROUP,
    JSF_DOC_FILL,
    JSF_DOC_IF_BREAK,
    JSF_DOC_INDENT_IF_BREAK,
    JSF_DOC_LINE_SUFFIX,
    JSF_DOC_LINE_SUFFIX_BOUNDARY,
    JSF_DOC_LINE,
    JSF_DOC_BREAK_PARENT,
    JSF_DOC_TRIM,
    JSF_DOC_LABEL,
} JsfDocKind;

typedef enum JsfAlignKind {
    JSF_ALIGN_WIDTH,
    JSF_ALIGN_TEXT,
    JSF_ALIGN_DEDENT_TO_ROOT,
    JSF_ALIGN_ROOT,
    JSF_ALIGN_DEDENT
} JsfAlignKind;

// Label bits (Prettier's label objects: {memberChain: true}, {embed, hug}, ...).
enum { JSF_LABEL_MEMBER_CHAIN = 1u << 0, JSF_LABEL_TAGGED = 1u << 1 };

typedef uint32_t JsfGroupId;  // 0 = none

typedef struct JsfDoc JsfDoc;
struct JsfDoc {
    uint8_t kind;  // JsfDocKind
    bool hard, soft, literal;  // Line
    uint8_t brk;               // Group: 0 no, 1 yes, 2 propagated
    bool negate;               // IndentIfBreak
    bool expanded;             // Group: parts are expandedStates
    uint8_t align_kind;        // JsfAlignKind
    int align_n;
    uint32_t label;
    JsfGroupId id;     // Group id, or IfBreak/IndentIfBreak groupId
    StrView str;       // String text, Align text
    JsfDoc *contents;  // Indent Align Group IndentIfBreak LineSuffix Label; IfBreak: breakContents
    JsfDoc *flat;      // IfBreak flatContents
    JsfDoc **parts;    // Array, Fill; Group expandedStates
    uint32_t n;
};

// A parts list being built (std::vector<Doc*>): grows in the arena.
typedef struct JsfParts {
    JsfDoc **items;
    size_t len, cap;
} JsfParts;

typedef struct JsfDocArena {
    Arena mem;  // docs, parts, strings
    size_t count;      // docs allocated
    size_t max_docs;   // budget (SIZE_MAX: none)
    bool exceeded;     // the budget ran out (BudgetExceeded)
    JsfGroupId next_id;
    // Shared singletons.
    JsfDoc *line;
    JsfDoc *softline;
    JsfDoc *hardline;     // [hardlineWithoutBreakParent, breakParent]
    JsfDoc *literalline;  // [literallineWithoutBreakParent, breakParent]
    JsfDoc *hardline_nobreak;
    JsfDoc *literalline_nobreak;
    JsfDoc *break_parent;
    JsfDoc *line_suffix_boundary;
    JsfDoc *trim;
} JsfDocArena;

void jdoc_arena_init(JsfDocArena *a);
void jdoc_arena_free(JsfDocArena *a);
JsfGroupId jdoc_new_id(JsfDocArena *a);  // NewId

// Parts lists.
void jdoc_push(JsfDocArena *a, JsfParts *p, JsfDoc *d);
void jdoc_push_all(JsfDocArena *a, JsfParts *p, const JsfParts *more);
/** @brief A copy of `n` docs (a std::vector built from a range). */
JsfParts jdoc_parts_of(JsfDocArena *a, JsfDoc *const *docs, size_t n);

// Builders (document/builders.js).
JsfDoc *jdoc_str(JsfDocArena *a, StrView s);  // s must outlive the arena; "" -> NULL
JsfDoc *jdoc_own(JsfDocArena *a, StrView s);  // copied into the arena
JsfDoc *jdoc_cstr(JsfDocArena *a, const char *s);  // a string literal
/** @brief Cat({...}): an Array of the `n` docs that follow. */
JsfDoc *jdoc_cat(JsfDocArena *a, int n, ...);
JsfDoc *jdoc_cat_parts(JsfDocArena *a, const JsfParts *parts);
JsfDoc *jdoc_indent(JsfDocArena *a, JsfDoc *contents);
JsfDoc *jdoc_align(JsfDocArena *a, int n, JsfDoc *contents);
JsfDoc *jdoc_align_text(JsfDocArena *a, StrView s, JsfDoc *contents);
JsfDoc *jdoc_dedent_to_root(JsfDocArena *a, JsfDoc *contents);
JsfDoc *jdoc_mark_as_root(JsfDocArena *a, JsfDoc *contents);
JsfDoc *jdoc_dedent(JsfDocArena *a, JsfDoc *contents);
JsfDoc *jdoc_group(JsfDocArena *a, JsfDoc *contents, bool should_break, JsfGroupId id);
JsfDoc *jdoc_conditional_group(JsfDocArena *a, const JsfParts *states, bool should_break);
JsfDoc *jdoc_fill(JsfDocArena *a, const JsfParts *parts);
JsfDoc *jdoc_if_break(JsfDocArena *a, JsfDoc *break_contents, JsfDoc *flat_contents, JsfGroupId group_id);
JsfDoc *jdoc_indent_if_break(JsfDocArena *a, JsfDoc *contents, JsfGroupId group_id, bool negate);
JsfDoc *jdoc_line_suffix(JsfDocArena *a, JsfDoc *contents);
JsfDoc *jdoc_label(JsfDocArena *a, uint32_t label, JsfDoc *contents);  // label 0 -> contents
JsfDoc *jdoc_join(JsfDocArena *a, JsfDoc *sep, const JsfParts *docs);
JsfParts jdoc_join_parts(JsfDocArena *a, JsfDoc *sep, const JsfParts *docs);
JsfDoc *jdoc_add_alignment_to_doc(JsfDocArena *a, JsfDoc *doc, int size, int tab_width);

// Utilities (document/utils.js).
bool jdoc_will_break(JsfDocArena *a, JsfDoc *doc);
bool jdoc_can_break(JsfDocArena *a, JsfDoc *doc);
bool jdoc_is_empty_doc(JsfDocArena *a, JsfDoc *doc);
void jdoc_propagate_breaks(JsfDocArena *a, JsfDoc *doc);
JsfDoc *jdoc_remove_lines(JsfDocArena *a, JsfDoc *doc);
JsfDoc *jdoc_clean_doc(JsfDocArena *a, JsfDoc *doc);
JsfDoc *jdoc_strip_trailing_hardline(JsfDocArena *a, JsfDoc *doc);
JsfDoc *jdoc_replace_end_of_line(JsfDocArena *a, StrView text);  // join(literalline, text.split("\n"))
JsfDoc *jdoc_replace_end_of_line_doc(JsfDocArena *a, JsfDoc *doc);  // mapDoc over strings

typedef struct JsfPrintOptions {
    int width;         // < 0: infinite (Number.POSITIVE_INFINITY); default 80
    int tab_width;     // default 2
    bool use_tabs;
    uint64_t *work;    // optional step counter (budget)
    uint64_t work_limit;  // default UINT64_MAX
} JsfPrintOptions;
void jdoc_print_options_init(JsfPrintOptions *o);

/** @brief printDocToString: lf line endings, no cursor. Appends to `out`.
 *  False when the work budget ran out (Prettier's port threw BudgetExceeded;
 *  `out` is then incomplete). */
bool jdoc_print_doc_to_string(JsfDocArena *a, JsfDoc *doc, const JsfPrintOptions *opts, Str *out);

// utils/get-string-width.js over UTF-8 text.
int jdoc_string_width(StrView s);
// JavaScript's String.prototype.length over UTF-8 text.
size_t jdoc_utf16_length(StrView s);

#ifdef __cplusplus
}
#endif

#endif  // MEP_JS_FORMAT_DOC_H
