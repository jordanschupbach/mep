#ifndef MEP_NIX_FORMAT_SYNTAX_H
#define MEP_NIX_FORMAT_SYNTAX_H

#include "base/mem.h"
#include "nix_format_trivia.h"
#include "nix_format_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixFmtTriviaView {
    NixFmtTriviaKind kind;
    bool doc;
    StrView text;
    const StrView *lines;
    size_t line_count;
} NixFmtTriviaView;

typedef struct NixFmtTriviaSpan {
    const NixFmtTriviaView *items;
    size_t count;
} NixFmtTriviaSpan;

// Syntax nodes and their arrays share the parse arena. Rewrites copy the
// affected path into a second arena and borrow the remaining subtrees.
typedef struct NixFmtAnnHdr NixFmtAnnHdr;
typedef struct NixFmtLeaf NixFmtLeaf;
typedef struct NixFmtWhole NixFmtWhole;
typedef struct NixFmtSyntaxStringPart NixFmtSyntaxStringPart;
typedef struct NixFmtStrAnn NixFmtStrAnn;
typedef struct NixFmtPathAnn NixFmtPathAnn;
typedef struct NixFmtInterpAnn NixFmtInterpAnn;
typedef struct NixFmtSimpleSel NixFmtSimpleSel;
typedef struct NixFmtSelector NixFmtSelector;
typedef struct NixFmtBinder NixFmtBinder;
typedef struct NixFmtTerm NixFmtTerm;
typedef struct NixFmtParamAttr NixFmtParamAttr;
typedef struct NixFmtParam NixFmtParam;
typedef struct NixFmtExpr NixFmtExpr;

typedef enum NixFmtSimpleSelKind {
    NIX_FMT_SIMPLE_SEL_ID,
    NIX_FMT_SIMPLE_SEL_INTERP,
    NIX_FMT_SIMPLE_SEL_STR,
} NixFmtSimpleSelKind;

typedef enum NixFmtBinderKind {
    NIX_FMT_BINDER_INHERIT,
    NIX_FMT_BINDER_ASSIGNMENT,
} NixFmtBinderKind;

typedef enum NixFmtTermKind {
    NIX_FMT_TERM_TOKEN,
    NIX_FMT_TERM_SIMPLE_STRING,
    NIX_FMT_TERM_INDENTED_STRING,
    NIX_FMT_TERM_PATH,
    NIX_FMT_TERM_LIST,
    NIX_FMT_TERM_SET,
    NIX_FMT_TERM_SELECTION,
    NIX_FMT_TERM_PARENTHESIZED,
} NixFmtTermKind;

typedef enum NixFmtParamKind {
    NIX_FMT_PARAM_ID,
    NIX_FMT_PARAM_SET,
    NIX_FMT_PARAM_CONTEXT,
} NixFmtParamKind;

typedef enum NixFmtExprKind {
    NIX_FMT_EXPR_TERM,
    NIX_FMT_EXPR_WITH,
    NIX_FMT_EXPR_LET,
    NIX_FMT_EXPR_ASSERT,
    NIX_FMT_EXPR_IF,
    NIX_FMT_EXPR_ABSTRACTION,
    NIX_FMT_EXPR_APPLICATION,
    NIX_FMT_EXPR_OPERATION,
    NIX_FMT_EXPR_MEMBER_CHECK,
    NIX_FMT_EXPR_NEGATION,
    NIX_FMT_EXPR_INVERSION,
} NixFmtExprKind;

#define NIX_FMT_SPAN(name, type) \
    typedef struct name {        \
        const type *items;       \
        size_t count;            \
    } name

struct NixFmtAnnHdr {
    NixFmtTriviaSpan pre;
    int line;
    StrView trail;
};

struct NixFmtLeaf {
    NixFmtAnnHdr ann;
    NixFmtTokenKind tok;
    StrView text;  // Integer, Float, Identifier, EnvPath (without the <>)
};

typedef struct NixFmtOptionalLeaf {
    NixFmtLeaf value;
    bool present;
} NixFmtOptionalLeaf;

struct NixFmtWhole {
    const NixFmtExpr *e;
    NixFmtTriviaSpan trivia;  // the final trivia
};

struct NixFmtSyntaxStringPart {
    bool interp;
    StrView text;              // !interp
    const NixFmtWhole *whole;  // interp
};

NIX_FMT_SPAN(NixFmtStrLine, NixFmtSyntaxStringPart);

NIX_FMT_SPAN(NixFmtStrLines, NixFmtStrLine);

struct NixFmtStrAnn {
    NixFmtAnnHdr ann;
    NixFmtStrLines lines;
};

struct NixFmtPathAnn {
    NixFmtAnnHdr ann;
    NixFmtStrLine parts;
};

struct NixFmtInterpAnn {
    NixFmtAnnHdr ann;
    NixFmtSyntaxStringPart part;
};

struct NixFmtSimpleSel {
    NixFmtSimpleSelKind kind;
    NixFmtLeaf id;
    NixFmtInterpAnn interp;
    NixFmtStrAnn str;
};

NIX_FMT_SPAN(NixFmtSimpleSels, NixFmtSimpleSel);

struct NixFmtSelector {
    NixFmtOptionalLeaf dot;
    NixFmtSimpleSel sel;
};

NIX_FMT_SPAN(NixFmtSelectors, NixFmtSelector);

struct NixFmtBinder {
    NixFmtBinderKind kind;
    NixFmtLeaf kw;           // Inherit: `inherit`
    const NixFmtTerm *from;  // Inherit: `(source)`, may be null
    NixFmtSimpleSels ids;    // Inherit
    NixFmtSelectors sels;    // Assignment: the attribute path
    NixFmtLeaf eq;           // Assignment: `=`
    const NixFmtExpr *rhs;   // Assignment
    NixFmtLeaf semi;
};

typedef const NixFmtTerm *NixFmtTermRef;

typedef struct NixFmtTermItem {
    bool comments;
    NixFmtTermRef value;
    NixFmtTriviaSpan trivia;
} NixFmtTermItem;

typedef struct NixFmtBinderItem {
    bool comments;
    NixFmtBinder value;
    NixFmtTriviaSpan trivia;
} NixFmtBinderItem;

NIX_FMT_SPAN(NixFmtTermItems, NixFmtTermItem);
NIX_FMT_SPAN(NixFmtBinderItems, NixFmtBinderItem);

struct NixFmtTerm {
    NixFmtTermKind kind;
    NixFmtLeaf leaf;             // Token
    NixFmtStrAnn str;            // SimpleString, IndentedString
    NixFmtPathAnn path;          // Path
    NixFmtOptionalLeaf rec;      // Set: `rec` or `let`
    NixFmtLeaf open, close;      // List, Set, Parenthesized
    NixFmtTermItems list_items;
    NixFmtBinderItems set_items;
    const NixFmtTerm *sel_term;  // Selection
    NixFmtSelectors sels;        // Selection
    NixFmtOptionalLeaf or_kw;    // Selection: `or` default
    const NixFmtTerm *or_def;
    const NixFmtExpr *paren;     // Parenthesized
};

struct NixFmtParamAttr {
    bool ellipsis;
    NixFmtLeaf name;  // or the `...`
    NixFmtOptionalLeaf qmark;
    const NixFmtExpr *def;
    NixFmtOptionalLeaf comma;
};

NIX_FMT_SPAN(NixFmtParamAttrs, NixFmtParamAttr);

struct NixFmtParam {
    NixFmtParamKind kind;
    NixFmtLeaf name;                    // Id
    NixFmtLeaf open, close;             // Set
    NixFmtParamAttrs attrs;
    const NixFmtParam *first, *second;  // Context: first @ second
    NixFmtLeaf at;
};

struct NixFmtExpr {
    NixFmtExprKind kind;
    const NixFmtTerm *term;
    // With: k1 `with` a k2 `;` b.  Let: k1 `let` binders k2 `in` a.
    // Assert: k1 a k2 `;` b.  If: k1 a k2 b k3 c.  Abstraction: param k1 `:` a.
    // Application: a b.  Operation: a k1 b.  MemberCheck: a k1 `?` sels.
    // Negation / Inversion: k1 a.
    NixFmtLeaf k1, k2, k3;
    const NixFmtExpr *a, *b, *c;
    NixFmtBinderItems binders;
    const NixFmtParam *param;
    NixFmtSelectors sels;
};

#undef NIX_FMT_SPAN

// Views are immutable and valid until the owning arena is freed. Combining
// views shares their text, so the input arenas must remain live too.
StrView nixfmt_syntax_text(Arena *arena, StrView text);
NixFmtTriviaSpan nixfmt_syntax_trivia(Arena *arena, const NixFmtTriviaRun *run);
NixFmtTriviaSpan nixfmt_trivia_concat(Arena *arena, NixFmtTriviaSpan left, NixFmtTriviaSpan right);
NixFmtTriviaSpan nixfmt_trivia_append_trail(Arena *arena, NixFmtTriviaSpan leading, StrView trailing);

// Boundary annotation updates copy the path into the supplied arena and
// retain borrowed links to the untouched nodes.
const NixFmtAnnHdr *nixfmt_first_expr_token(const NixFmtExpr *expr);
const NixFmtAnnHdr *nixfmt_first_term_token(const NixFmtTerm *term);
const NixFmtAnnHdr *nixfmt_last_expr_token(const NixFmtExpr *expr);
const NixFmtExpr *nixfmt_replace_first_token(Arena *arena, const NixFmtExpr *expr, NixFmtAnnHdr annotation);
const NixFmtExpr *nixfmt_replace_last_token(Arena *arena, const NixFmtExpr *expr, NixFmtAnnHdr annotation);

// Equality ignores trivia and source lines. Check depth before comparing
// trees produced from unrestricted input because equality recurses.
bool nixfmt_syntax_equal(const NixFmtWhole *a, const NixFmtWhole *b);
int nixfmt_syntax_max_depth(const NixFmtWhole *whole);
bool nixfmt_comment_words_equal(const NixFmtWhole *a, const NixFmtWhole *b);

// Returns the next whitespace-delimited comment word or an empty view at EOF.
StrView nixfmt_comment_word(StrView text, size_t *offset);

#ifdef __cplusplus
}
#endif
#endif
