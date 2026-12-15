#ifndef MEP_CPP_PARSE_SCAN_H
#define MEP_CPP_PARSE_SCAN_H

#include "base/map.h"
#include "cpp_ast_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CppScanToken {
    CppLexKind kind;
    StrView text;
    bool space_before;
} CppScanToken;

typedef struct CppScanSource {
    const void *context;
    CppScanToken (*at)(const void *context, size_t index);
    size_t count;
} CppScanSource;

void cpp_scan_collect_templates(CppScanSource source, StrMap *names);
size_t cpp_scan_template_arguments(CppScanSource source, const StrMap *names, size_t start, bool *leftover);
size_t cpp_scan_qualified_name(CppScanSource source, const StrMap *names, size_t start);
bool cpp_scan_declaration_ahead(CppScanSource source, const StrMap *names, size_t start);
bool cpp_scan_cast_ahead(CppScanSource source, const StrMap *names, size_t start);
bool cpp_scan_lambda_ahead(CppScanSource source, size_t start);
size_t cpp_scan_skip_balanced(CppScanSource source, size_t start);
size_t cpp_scan_skip_declaration(CppScanSource source, size_t start);
bool cpp_scan_constructor_arguments(CppScanSource source, const StrMap *names, size_t start);
bool cpp_scan_range_for(CppScanSource source, size_t start);

typedef enum CppScanTemplateClose {
    CPP_SCAN_NO_CLOSE,
    CPP_SCAN_CONSUME_CLOSE,
    CPP_SCAN_SPLIT_CLOSE,
} CppScanTemplateClose;
// A split advances the source start and leaves the remainder in token.
CppScanTemplateClose cpp_scan_template_close(CppScanToken *token, CppPos *start);

static inline void cpp_scan_advance(size_t *index, CppLexKind kind) {
    if (kind != CPP_LEX_END) (*index)++;
}

static inline bool cpp_scan_consume(size_t *index, CppScanToken token, CppLexKind kind, const char *text) {
    if (token.kind != kind || !sv_eq_cstr(token.text, text)) return false;
    cpp_scan_advance(index, token.kind);
    return true;
}

bool cpp_scan_macro_name(StrView name);
size_t cpp_scan_macro_end(CppScanSource source, size_t start);
bool cpp_scan_standalone_macro(CppScanSource source, size_t start);
int cpp_scan_binary_precedence(StrView op);
bool cpp_scan_assignment_op(StrView op);
Str cpp_scan_spell(CppScanSource source, size_t from, size_t to);

#ifdef __cplusplus
}
#endif
#endif
