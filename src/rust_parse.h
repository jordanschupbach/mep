#pragma once
// Derived from rustc 1.97.1 (MIT OR Apache-2.0). Text and node arrays
// borrow the parse arena unless the API specifies otherwise.
#include "rust_ast.h"
typedef uint8_t FragmentKind;
enum {FragmentKind_Expr=0,FragmentKind_Ty=1,FragmentKind_Pat=2,FragmentKind_Items=3,FragmentKind_Stmts=4,FragmentKind_ExprList=5,FragmentKind_Path=6,FragmentKind_Block=7};
typedef struct ParseOptions ParseOptions;
typedef struct Diagnostic Diagnostic;
typedef struct Fragment Fragment;
typedef struct ParseResult ParseResult;
typedef ARRAY(Diagnostic) DiagnosticVec;
struct ParseOptions {
Edition edition;
uint32_t max_depth;
uint64_t work_budget;
bool strip_shebang_frontmatter;
};
struct Diagnostic {
StrView message;
Span span;
uint32_t line;
uint32_t col;
bool after_fatal;
};
struct Fragment {
FragmentKind kind;
Expr * expr;
Ty * ty;
Pat * pat;
Path * path;
Block * block;
ItemPtrVec items;
StmtPtrVec stmts;
ExprPtrVec exprs;
DiagnosticVec diagnostics;
uint32_t end_tok;
bool ok;
};
struct ParseResult {
StrView source;
Edition edition;
TokenVec tokens;
uint32tVec partner;
CommentVec comments;
Span shebang;
Span frontmatter;
Crate * crate;
DiagnosticVec diagnostics;
Arena arena;
LineIndex lines;
ParseOptions options;
};
#define INIT_ParseOptions {.edition=RUST_EDITION_E2021,.max_depth=256,.strip_shebang_frontmatter=true}
#define INIT_ParseResult {.edition=RUST_EDITION_E2021,.options={.edition=RUST_EDITION_E2021,.max_depth=256,.strip_shebang_frontmatter=true}}
// The returned tree owns all source text, tokens and fragment allocations.
// Release it after the last use of any fragment with rust_parse_free.
ParseResult *rust_parse_file(StrView text,ParseOptions opts);
void rust_parse_free(ParseResult *r);
Fragment rust_parse_fragment(ParseResult *file,uint32_t lo,uint32_t hi,FragmentKind kind,bool prefix);
ParseResult *rust_parse_string_fragment(StrView text,FragmentKind kind,Fragment *out,ParseOptions opts);
static inline StrView parse_result_text(const ParseResult *r,Span s){return sv_sub(r->source,s.lo,s.hi-s.lo);}
Str rust_dump_crate(const ParseResult *r);
Str rust_dump_expr(const ParseResult *r,const Expr *e);

