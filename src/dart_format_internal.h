#ifndef MEP_DART_FORMAT_INTERNAL_H
#define MEP_DART_FORMAT_INTERNAL_H

// mep's Dart formatter, internals: the lexer (dart_format_lex.c), the parser
// building a syntax tree shaped after the analyzer's AST (dart_format_parse.c)
// and the printer turning it into a Prettier-style document
// (dart_format_print.c, over js_format_doc.h's IR and line printer), modelled
// on dart_style's tall style (Dart 3.7+, as `dart format` 3.13 prints it).
//
// Comments are not tree nodes: like the analyzer's tokens, every token
// carries the comments that precede it, and the printer writes them where it
// writes the token -- so every comment is printed exactly once as long as
// every token is.

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "js_format_doc.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum DartTokKind {
    DT_EOF,
    DT_IDENT,    // identifiers and keywords alike; the parser tells them apart by text
    DT_NUMBER,
    DT_STRING,   // a piece of a string literal: see DartTok's flags
    DT_INTERP_OPEN,   // `${` inside a string
    DT_INTERP_CLOSE,  // the `}` that ends it
    DT_OP,       // punctuation and operators
    DT_SCRIPT,   // #! line
} DartTokKind;

// String piece flags.
enum {
    DT_STR_OPEN = 1,       // starts with the opening quote
    DT_STR_CLOSE = 2,      // ends with the closing quote
    DT_STR_MULTILINE = 4,  // the literal is ''' or """
    DT_STR_RAW = 8,
};

typedef struct DartComment {
    uint32_t start, end;
    uint32_t lines_before;  // newlines between the previous token/comment and this one
    bool line;              // `//`
} DartComment;

typedef struct DartTok {
    uint8_t kind;   // DartTokKind
    uint8_t flags;  // DT_STR_*
    uint32_t start, end;
    uint32_t line;  // 0-based line of `start`
    uint32_t comments, ncomments;  // DartParser.comments[comments .. +ncomments): the ones before this token
    uint32_t lines_before;         // newlines between the previous comment/token and this token
} DartTok;

typedef enum DartKind {
    DN_TOKEN_LIST,  // a generic run of tokens and nodes, printed with spacing rules
    // Unit level.
    DN_UNIT,
    DN_DIRECTIVE,      // library / import / export / part / part of
    DN_COMBINATOR,     // show a, b / hide a, b
    DN_CONFIGURATION,  // if (a.b == 'c') 'uri'
    DN_ANNOTATION,     // @name, @name.x(args), @Name<T>(args)
    DN_CLASS,          // class / mixin / extension / extension type / enum (the header + body)
    DN_HEADER_CLAUSE,  // extends A / with A, B / implements A / on A, B
    DN_CLASS_BODY,     // { members }
    DN_ENUM_BODY,      // { values ; members }
    DN_ENUM_VALUE,
    DN_TYPEDEF,
    DN_FUNCTION,       // function / method / getter / setter / operator / constructor declaration
    DN_FUNCTION_BODY,  // => expr ;  |  async? block  |  ;  | = redirect;
    DN_INITIALIZERS,   // : a = 1, super(x), assert(y)
    DN_VARIABLES,      // [metadata] modifiers type? a = 1, b
    DN_VARIABLE,       // a = 1
    DN_REPRESENTATION, // extension type's (Type name)
    // Types and parameters.
    DN_TYPE,           // a named type, function type or record type
    DN_TYPE_ARGS,      // <...>
    DN_TYPE_PARAMS,    // <T extends X, U>
    DN_TYPE_PARAM,
    DN_PARAMS,         // ( ... [ ... ] / { ... } )
    DN_PARAM,
    DN_RECORD_TYPE_FIELDS, // ( ... ) of a record type
    // Statements.
    DN_BLOCK,
    DN_EXPR_STMT,
    DN_LOCAL_VARS,     // DN_VARIABLES ;
    DN_LOCAL_FUNCTION,
    DN_IF,
    DN_FOR,
    DN_FOR_PARTS,      // ( init ; cond ; updaters ) or ( decl in expr )
    DN_WHILE,
    DN_DO,
    DN_SWITCH,         // statement
    DN_SWITCH_CASE,    // labels: case p when g: / default: + statements
    DN_TRY,
    DN_CATCH,          // on T catch (e, s) block / finally block
    DN_RETURN,         // return / break / continue / yield / rethrow / throw-less jumps
    DN_ASSERT,
    DN_LABELED,
    DN_EMPTY,
    DN_PATTERN_DECL,   // var (a, b) = e ;
    // Expressions.
    DN_ATOM,           // identifier, number, true/false/null, this, super, symbol
    DN_STRING,         // one string literal with its interpolations
    DN_ADJACENT,       // adjacent strings
    DN_INTERP,         // ${ expr }
    DN_BINARY,         // a op b (also `is`, `as`, `??`)
    DN_PREFIX,         // -a, !a, await a, ++a
    DN_POSTFIX,        // a++, a!
    DN_CONDITIONAL,    // a ? b : c
    DN_ASSIGN,         // a = b, a += b
    DN_CASCADE,        // target ..a ..b
    DN_CASCADE_SECTION,
    DN_PROPERTY,       // target.name / target?.name
    DN_INDEX,          // target[i] / target?[i]
    DN_CALL,           // target<T>(args) (target may be a property: a method call)
    DN_ARGS,           // ( args )
    DN_NAMED,          // name: expr
    DN_LIST,           // const <T>[ elements ]
    DN_MAP,            // const <K, V>{ elements } (set or map)
    DN_MAP_ENTRY,
    DN_SPREAD,         // ...e / ...?e
    DN_IF_ELEMENT,
    DN_FOR_ELEMENT,
    DN_NULL_AWARE_ELEMENT,  // ?e
    DN_RECORD,         // (a, b: c)
    DN_PAREN,          // (e)
    DN_FUNC_EXPR,      // <T>(params) body
    DN_NEW,            // new/const Type.name(args)
    DN_THROW,
    DN_SWITCH_EXPR,
    DN_SWITCH_EXPR_CASE,  // pattern when guard => expr
    DN_TYPE_EXPR,      // a type used as a value or a generic instantiation `f<int>`
    DN_DOT_SHORTHAND,  // .name / .new / const .name
    // Patterns.
    DN_PAT_BINARY,     // p || q, p && q
    DN_PAT_RELATIONAL, // == e, < e
    DN_PAT_CAST,       // p as T
    DN_PAT_POSTFIX,    // p? / p!
    DN_PAT_VAR,        // var x / final T x / T x / _
    DN_PAT_CONST,      // a constant expression
    DN_PAT_LIST,
    DN_PAT_MAP,
    DN_PAT_MAP_ENTRY,
    DN_PAT_RECORD,
    DN_PAT_FIELD,      // name: p / :p
    DN_PAT_OBJECT,     // Type(fields)
    DN_PAT_PAREN,
    DN_PAT_REST,       // ... / ...p
    DN_GUARD,          // when expr
    DN_KIND_COUNT
} DartKind;

typedef struct DartNode DartNode;

// A node is the tokens and child nodes it spans, in source order. A child is
// a token when `node` is NULL.
typedef struct DartItem {
    DartNode *node;
    uint32_t tok;
} DartItem;

struct DartNode {
    uint16_t kind;  // DartKind
    uint16_t sub;   // per kind: see the parser (e.g. DN_CLASS: the keyword token's kind)
    uint8_t eager;  // printer: an argument list or collection that must split
    void *memo;     // printer: docs built for the node
    uint32_t first, last;  // token range, inclusive
    DartItem *items;
    uint32_t n, cap;
};

typedef ARRAY(DartTok) DartToks;
typedef ARRAY(DartComment) DartComments;

typedef struct DartSource {
    StrView text;
    DartToks toks;
    DartComments comments;
    Str error;
    uint32_t error_line;  // 1-based
} DartSource;

// Lexing: fills toks (ending with DT_EOF, whose comments are the file's
// trailing comments) and comments. False with `error` set on a lexical error.
bool dart_lex(DartSource *src);
void dart_source_free(DartSource *src);

static inline StrView dart_tok_text(const DartSource *src, uint32_t t) {
    const DartTok *k = &src->toks.items[t];
    return sv_sub(src->text, k->start, k->end - k->start);
}
static inline bool dart_tok_is(const DartSource *src, uint32_t t, const char *s) {
    return sv_eq_cstr(dart_tok_text(src, t), s);
}

typedef struct DartParser {
    DartSource *src;
    Arena *arena;
    uint32_t pos;
    bool failed;
    uint32_t depth;
    uint32_t spec;  // > 0 while speculating: failures are not reported
} DartParser;

// Parsing: the compilation unit, or NULL with src->error set.
DartNode *dart_parse_unit(DartSource *src, Arena *arena);

// Printing.
typedef struct DartPrintOptions {
    int width;
    int indent;  // leading indentation of the whole unit
} DartPrintOptions;

bool dart_print_unit(DartSource *src, DartNode *unit, const DartPrintOptions *opts, Str *out, Str *error);

// Tree helpers shared by the parser and the printer.
static inline bool dart_item_is_tok(const DartItem *it) { return it->node == NULL; }
const char *dart_kind_name(int kind);

#endif  // MEP_DART_FORMAT_INTERNAL_H
