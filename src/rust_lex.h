#pragma once
// Derived from rustc 1.97.1 (MIT OR Apache-2.0). Text and node arrays
// borrow the parse arena unless the API specifies otherwise.
#include "base/str.h"
#include "base/arena_array.h"
#include "rust_lex_stream.h"
#include "rust_lex_text.h"
typedef uint8_t Edition;
typedef uint8_t Tok;
typedef uint8_t LitKind;
typedef uint8_t Spacing;
enum {Spacing_Alone=0,Spacing_Joint=1,Spacing_JointHidden=2};
typedef uint8_t Delim;
enum {Delim_Paren=0,Delim_Brace=1,Delim_Bracket=2};
typedef uint8_t Kw;
typedef uint8_t CommentKind;
enum {CommentKind_Line=0,CommentKind_Block=1};
typedef uint8_t DocStyle;
enum {DocStyle_None=0,DocStyle_Outer=1,DocStyle_Inner=2};
typedef struct Span Span;
typedef struct Token Token;
typedef struct Comment Comment;
typedef struct LexDiag LexDiag;
typedef struct LexOptions LexOptions;
typedef struct LexResult LexResult;
typedef struct LineCol LineCol;
typedef struct LineIndex LineIndex;
typedef ARRAY(Token) TokenVec;
typedef ARRAY(uint32_t) uint32tVec;
typedef ARRAY(Comment) CommentVec;
typedef ARRAY(LexDiag) LexDiagVec;
typedef ARRAY(StrView) StrViewVec;
struct Span {
uint32_t lo;
uint32_t hi;
};
struct Token {
Tok kind;
Kw kw;
bool raw;
LitKind lit;
uint8_t n_hashes;
DocStyle doc;
CommentKind doc_kind;
Spacing spacing;
bool synthetic;
Span span;
StrView sym;
StrView suffix;
};
struct Comment {
CommentKind kind;
DocStyle doc;
Span span;
};
struct LexDiag {
StrView message;
Span span;
};
struct LexOptions {
Edition edition;
bool strip_shebang_frontmatter;
};
struct LexResult {
TokenVec tokens;
uint32tVec partner;
CommentVec comments;
LexDiagVec errors;
LexDiagVec late_errors;
bool fatal;
int fatal_index;
Span shebang;
Span frontmatter;
};
struct LineCol {
uint32_t line;
uint32_t col;
};
struct LineIndex {
StrView src_;
uint32tVec starts_;
};
#define INIT_Token {.kind=RUST_TOK_Question,.lit=RUST_LIT_Err}
#define INIT_LexOptions {.edition=RUST_EDITION_E2021,.strip_shebang_frontmatter=true}
#define INIT_LexResult {.fatal_index=-1}
#define INIT_LineCol {.line=1,.col=1}
static inline Span span_to(Span a,Span b){return (Span){a.lo<b.lo?a.lo:b.lo,a.hi>b.hi?a.hi:b.hi};}
static inline Span span_shrink_to_lo(Span a){return (Span){a.lo,a.lo};}
static inline Span span_shrink_to_hi(Span a){return (Span){a.hi,a.hi};}
static inline Span span_until(Span a,Span b){return (Span){a.lo,b.lo>a.lo?b.lo:a.lo};}
static inline Span span_between(Span a,Span b){return (Span){a.hi,b.lo>a.hi?b.lo:a.hi};}
static inline Span span_with_lo(Span a,uint32_t lo){return (Span){lo,a.hi};}
static inline Span span_with_hi(Span a,uint32_t hi){return (Span){a.lo,hi};}
static inline bool span_is_empty(Span a){return a.lo==a.hi;}
static inline bool span_contains(Span a,Span b){return a.lo<=b.lo && b.hi<=a.hi;}
static inline bool span_eq(Span a,Span b){return a.lo==b.lo && a.hi==b.hi;}
StrView rust_keep(Arena *a, StrView s);
StrView rust_take(Arena *a, Str s);
StrView rust_concat(Arena *a,StrView x,StrView y);
StrView rust_token_to_string(Token t,StrView src);
LineIndex rust_line_index(Arena *a,StrView src);
LineCol rust_line_at(LineIndex lines,uint32_t offset);
LexResult rust_lex(Arena *a,StrView src,LexOptions opts);

