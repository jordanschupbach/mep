#ifndef MEP_TS_GENERATE_REGEX_AST_H
#define MEP_TS_GENERATE_REGEX_AST_H

#include "base/str.h"
#include "regex_unicode.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum TsRegexFlag {
    TS_FLAG_NEGATION, TS_FLAG_CASE_INSENSITIVE, TS_FLAG_MULTI_LINE, TS_FLAG_DOT_MATCHES_NEW_LINE,
    TS_FLAG_SWAP_GREED, TS_FLAG_UNICODE, TS_FLAG_CRLF, TS_FLAG_IGNORE_WHITESPACE,
} TsRegexFlag;
typedef ARRAY(TsRegexFlag) TsRegexFlags;

typedef struct TsRegexQuery {
    bool negated, has_value, not_equal;
    Str name, value;
} TsRegexQuery;

typedef enum TsRegexItemKind {
    TS_ITEM_EMPTY, TS_ITEM_LITERAL, TS_ITEM_RANGE, TS_ITEM_ASCII, TS_ITEM_UNICODE,
    TS_ITEM_PERL, TS_ITEM_BRACKETED, TS_ITEM_UNION,
} TsRegexItemKind;

typedef struct TsRegexClassItem TsRegexClassItem;
typedef struct TsRegexClassSet TsRegexClassSet;
typedef ARRAY(TsRegexClassItem) TsRegexClassItems;

struct TsRegexClassItem {
    TsRegexItemKind kind;
    uint32_t c, end;
    const TsRegexAsciiClass *ascii;
    TsRegexPerlClass perl;
    bool negated;
    TsRegexQuery unicode;
    TsRegexClassSet *bracketed;
    TsRegexClassItems items;
};

typedef enum TsRegexClassOp {
    TS_CLASS_INTERSECTION, TS_CLASS_DIFFERENCE, TS_CLASS_SYMMETRIC_DIFFERENCE,
} TsRegexClassOp;

struct TsRegexClassSet {
    bool binary;
    TsRegexClassOp op;
    TsRegexClassItem item;
    TsRegexClassSet *lhs, *rhs;
};

typedef enum TsRegexAstKind {
    TS_AST_EMPTY, TS_AST_FLAGS, TS_AST_LITERAL, TS_AST_DOT, TS_AST_ASSERTION, TS_AST_CLASS_UNICODE,
    TS_AST_CLASS_PERL, TS_AST_CLASS_BRACKETED, TS_AST_REPETITION, TS_AST_GROUP, TS_AST_ALTERNATION, TS_AST_CONCAT,
} TsRegexAstKind;

typedef enum TsRegexGroupKind {
    TS_GROUP_CAPTURE_INDEX, TS_GROUP_CAPTURE_NAME, TS_GROUP_NON_CAPTURING,
} TsRegexGroupKind;
typedef struct TsRegexAst TsRegexAst;
typedef ARRAY(TsRegexAst) TsRegexAsts;

struct TsRegexAst {
    TsRegexAstKind kind;
    uint32_t c;
    TsRegexFlags flags;
    TsRegexQuery unicode;
    TsRegexPerlClass perl;
    bool negated;
    TsRegexClassSet *set;
    uint32_t min, max;
    bool has_max, greedy;
    TsRegexGroupKind group_kind;
    uint32_t capture_index;
    Str capture_name;
    TsRegexAsts asts;
};

void ts_regex_query_free(TsRegexQuery *query);
void ts_regex_query_parse(TsRegexQuery *query, StrView name);
void ts_regex_class_item_free(TsRegexClassItem *item);
void ts_regex_class_set_free(TsRegexClassSet *set);
void ts_regex_ast_free(TsRegexAst *ast);
void ts_regex_ast_set_flags(TsRegexAst *ast, const TsRegexFlag *flags, size_t count);

// These functions take ownership of their node and subtree arguments.
void ts_regex_ast_push(TsRegexAst *parent, TsRegexAst child);
void ts_regex_class_item_push(TsRegexClassItem *parent, TsRegexClassItem child);
TsRegexClassSet *ts_regex_class_set_item(TsRegexClassItem item);
TsRegexClassSet *ts_regex_class_set_binary(TsRegexClassOp op, TsRegexClassSet *lhs, TsRegexClassSet *rhs);

#ifdef __cplusplus
}
#endif
#endif
