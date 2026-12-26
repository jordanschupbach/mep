#ifndef MEP_HASKELL_FORMAT_INTERNAL_H
#define MEP_HASKELL_FORMAT_INTERNAL_H

// The Haskell formatter's printer: a port of ormolu's R monad
// (Ormolu.Printer.Internal and .Combinators) over a tree-sitter-haskell
// tree. Shared by haskell_format_print.c (the monad and comments),
// haskell_format_expr.c (expressions, patterns, types) and
// haskell_format_decl.c (the module, imports and declarations).

#include "base/array.h"
#include "base/str.h"

#include <tree_sitter/api.h>

typedef enum HfReq {
    HF_REQ_NOTHING,
    HF_REQ_SPACE,
    HF_REQ_NEWLINE,
    HF_AFTER_NEWLINE,
    HF_VERY_BEGINNING,
} HfReq;

// A comment of the input (or a pragma ormolu treats like one), in order.
typedef struct HfComment {
    uint32_t start, end; // bytes
    int start_row, end_row, start_col;
    int block;           // 0 line comment, 1 {- -}, 2 pragma {-# #-}
    bool atoms_before;   // code precedes it on its first line
    bool haddock;        // -- | , -- ^ , {-| : documents a declaration
    StrList lines;       // normalized lines, ormolu's mkComment
} HfComment;

typedef ARRAY(HfComment) HfComments;

// A file-header pragma ormolu sorts: LANGUAGE (one per extension),
// OPTIONS_GHC, OPTIONS_HADDOCK, with the comments that came before it.
typedef struct HfPragma {
    int cls;     // 0 pack, 1 normal, 2 disabling (NoX), 3 final, 4 OPTIONS_GHC, 5 OPTIONS_HADDOCK
    Str text;    // the extension or the options
    size_t comments_from, comments_to; // indexes into Hf.comments
    size_t order;
} HfPragma;

typedef ARRAY(HfPragma) HfPragmas;

typedef struct HfPending {
    bool same_line;
    Str text;
} HfPending;

typedef ARRAY(HfPending) HfPendings;

typedef enum HfMarkKind { HF_MARK_NONE, HF_MARK_COMMENT, HF_MARK_STATEMENT } HfMarkKind;

typedef struct HfSpan {
    int start_row, start_col, end_row, end_col;
    uint32_t start, end;
} HfSpan;

typedef ARRAY(HfSpan) HfSpans;

// ormolu's FixityApproximation: a direction (0 when imports disagree) and
// a precedence range, with the operator's name.
typedef struct HfFix {
    char dir; // 'l', 'r', 'n', or 0
    int min, max;
    StrView name;
    bool named;
} HfFix;

// An import as ormolu's fixity lookup sees it.
typedef struct HfFixImport {
    StrView module, alias;
    bool qualified;
    int list; // 0 everything, 1 only the names, 2 all but the names (hiding)
    StrList names;
} HfFixImport;

typedef ARRAY(HfFixImport) HfFixImports;

typedef struct Hf {
    StrView src;
    TSTree *tree;
    // output state (ormolu's SC)
    Str out;
    int col;
    int line_indent;
    HfReq req;
    HfPendings pending;
    HfMarkKind mark;
    HfSpan mark_span;
    int line_atom_end_row; // end row of the last atom's enclosing span on this output line, -1 if none
    // reader context (ormolu's RC), saved and restored by hand
    int indent;
    bool multiline;
    bool braces;
    HfSpans enclosing;
    // comments
    HfComments comments;
    size_t next_comment;
    // starts of the code tokens, sorted (comments and pragmas excluded)
    ARRAY(uint32_t) leaves;
    // the file-header pragmas, and whether `qualified` goes after the module name
    HfPragmas header_pragmas;
    bool qualified_post;
    // the imports operator fixities come from
    HfFixImports fix_imports;
    // a refusal
    bool failed;
    Str error;
    int error_line;
} Hf;

typedef struct HfCtx {
    int indent;
    bool multiline, braces;
} HfCtx;

static inline HfCtx hf_save(const Hf *h) { return (HfCtx){h->indent, h->multiline, h->braces}; }
static inline void hf_restore(Hf *h, HfCtx c) {
    h->indent = c.indent;
    h->multiline = c.multiline;
    h->braces = c.braces;
}

// --- the monad --------------------------------------------------------------
void hf_txt(Hf *h, StrView text);
void hf_txt_c(Hf *h, const char *text);
void hf_atom(Hf *h, StrView text); // text that is an AST atom (for comment placement)
void hf_interfering(Hf *h, const char *text);
void hf_space(Hf *h);
void hf_newline(Hf *h);
void hf_breakpoint(Hf *h);       // space when single-line, newline when multi-line
void hf_breakpoint_tight(Hf *h); // nothing when single-line, newline when multi-line
int hf_inci_begin(Hf *h);        // returns the indent to restore
void hf_sitcc_begin(Hf *h);      // call between hf_save/hf_restore
void hf_fail(Hf *h, TSNode at, const char *why);

// --- nodes ------------------------------------------------------------------
StrView hf_text(const Hf *h, TSNode n);
HfSpan hf_span(TSNode n);
bool hf_one_line(TSNode n);
bool hf_is(TSNode n, const char *type);
bool hf_is_extra(TSNode n);
TSNode hf_field(TSNode n, const char *field);
size_t hf_children(TSNode n, TSNode *out, size_t cap); // named, non-extra children
bool hf_same_line(TSNode a, TSNode b);                 // a's end and b's start on one row

// located: preceding comments, enclosing span, layout from the node's span.
typedef struct HfLoc {
    HfCtx ctx;
    TSNode node;
} HfLoc;
HfLoc hf_enter(Hf *h, TSNode n);
void hf_leave(Hf *h, HfLoc loc);
void hf_spit_preceding(Hf *h, uint32_t before, int row);
void hf_spit_following(Hf *h, TSNode n);
void hf_spit_remaining(Hf *h);
void hf_skip_comments_in(Hf *h, TSNode n); // comments inside a node printed verbatim
void hf_set_statement_mark(Hf *h, TSNode n);
void hf_spit_comment(Hf *h, HfComment *c); // ormolu's spitCommentNow

// Verbatim printing of a node: its text, every further line shifted with it.
void hf_verbatim(Hf *h, TSNode n);

// --- printers ---------------------------------------------------------------
typedef enum HfPlacement { HF_NORMAL, HF_HANGING } HfPlacement;

void hf_expr(Hf *h, TSNode n);
void hf_expr_s(Hf *h, TSNode n, bool shifted, bool applicand);
void hf_pat(Hf *h, TSNode n);
void hf_type(Hf *h, TSNode n);
HfPlacement hf_expr_placement(const Hf *h, TSNode n);
void hf_name(Hf *h, TSNode n);
void hf_local_binds(Hf *h, TSNode binds);
void hf_decl(Hf *h, TSNode n);
void hf_decls(Hf *h, TSNode *items, size_t count, bool respect_grouping);
void hf_module(Hf *h, TSNode root);
void hf_context(Hf *h, TSNode ctx_child); // the constraint(s) before =>, parenthesized
void hf_match_rhs(Hf *h, TSNode head_last, TSNode *matches, size_t nmatches, TSNode binds, int style);

// match group styles
enum { HF_STYLE_FUNCTION, HF_STYLE_PATBIND, HF_STYLE_CASE, HF_STYLE_LAMBDA, HF_STYLE_LAMBDACASE };

// --- fixities ---------------------------------------------------------------
HfFix hf_fixity(const Hf *h, StrView op);
void hf_fixity_setup(Hf *h, TSNode root, bool implicit_prelude);
void hf_fixity_free(Hf *h);

#endif
