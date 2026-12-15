#ifndef MEP_CPP_PARSE_EXPR_H
#define MEP_CPP_PARSE_EXPR_H

#include "cpp_parse_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { CPP_PARSE_MAX_DEPTH = 150, CPP_PARSE_MAX_ERRORS = 200 };

typedef struct CppParseDiagnostics {
    int last_error_line, error_count;
    size_t (*size)(void *context);
    void (*shrink)(void *context, size_t size);
    void (*append)(void *context, const CppPos *start, const CppPos *end, const char *code, StrView message);
} CppParseDiagnostics;

typedef struct CppParseSnapshot {
    size_t index, error_size;
    int last_error_line, error_count;
} CppParseSnapshot;

struct CppStmtParser;

typedef struct CppExprToken {
    CppScanToken token;
    CppPos start, end;
    bool bol, from_macro;
} CppExprToken;

// The callbacks return owned nodes. make_node takes ownership of its children.
typedef struct CppExprParser {
    void *context;
    size_t *index;
    int *depth;
    bool *truncated;
    int *no_greater;
    void (*token_at)(void *context, size_t index, CppExprToken *out);
    CppScanSource scan;
    const StrMap *template_names;
    size_t *statement_start;
    const struct CppStmtParser *statements;
    CppParseDiagnostics *diagnostics;
    bool (*eat_template_close)(void *context);
    StrView (*name)(const CppNodeFields *node);
    void (*append_name)(CppNodeFields *node, StrView suffix);
    void (*insert_child)(CppNodeFields *parent, CppNodeFields *child, bool first);
    void (*move_children)(CppNodeFields *parent, CppNodeFields *source);
    CppNodeFields *(*make_node)(void *context, CppNodeKind kind, StrView name, StrView value,
                                CppNodeFields *const *children, size_t count);
} CppExprParser;

CppParseSnapshot cpp_parse_save(const CppExprParser *parser);
bool cpp_parse_errors_since(const CppExprParser *parser, CppParseSnapshot snapshot);
void cpp_parse_restore(const CppExprParser *parser, CppParseSnapshot snapshot);
void cpp_parse_error(const CppExprParser *parser, const char *code, StrView message);

CppNodeFields *cpp_parse_expression(const CppExprParser *parser);
CppNodeFields *cpp_parse_assignment(const CppExprParser *parser);
CppNodeFields *cpp_parse_braced_init(const CppExprParser *parser);
void cpp_parse_requires(const CppExprParser *parser, bool expression_context);
void cpp_parse_call_arguments(const CppExprParser *parser, CppNodeFields *parent);

typedef struct CppParsedName {
    Str spelled, last, qualifier;
    StrList args;
    CppPos start, name_pos, name_end;
    bool valid;
} CppParsedName;

void cpp_parse_qualified_name(const CppExprParser *parser, CppParsedName *name);
void cpp_parsed_name_free(CppParsedName *name);
Str cpp_parse_operator_name(const CppExprParser *parser);

#ifdef __cplusplus
}
#endif
#endif
