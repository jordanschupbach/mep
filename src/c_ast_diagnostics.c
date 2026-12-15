#include "c_ast_diagnostics.h"

#include "base/sort.h"

enum { MAX_PARSER_ERRORS = 200 };

void c_ast_parser_diagnostics_init(CAstParserDiagnostics *diagnostics, CAstFrontend *frontend) {
    *diagnostics = (CAstParserDiagnostics){frontend, -1};
}

bool c_ast_parser_error_budget_spent(const CAstParserDiagnostics *diagnostics) {
    return diagnostics->frontend->errors.len >= MAX_PARSER_ERRORS;
}

void c_ast_parser_error(CAstParserDiagnostics *diagnostics, CAstLexSpan span, const char *code, StrView message) {
    if (c_ast_parser_error_budget_spent(diagnostics) || span.start.line == diagnostics->last_error_line) return;
    diagnostics->last_error_line = span.start.line;
    if (!c_ast_position_less(span.start, span.end)) span.end = (CPos){span.start.line, span.start.col + 1};
    array_push(&diagnostics->frontend->errors, ((CAstFrontendError){span, code, str_from(message)}));
}

size_t c_ast_parser_error_count(const CAstParserDiagnostics *diagnostics) {
    return diagnostics->frontend->errors.len;
}

void c_ast_parser_truncate_errors(CAstParserDiagnostics *diagnostics, size_t count) {
    CAstFrontend *frontend = diagnostics->frontend;
    while (frontend->errors.len > count) {
        str_free(&frontend->errors.items[--frontend->errors.len].message);
    }
}

static int compare_errors(const void *a, const void *b, void *context) {
    (void)context;
    const CAstFrontendError *first = a;
    const CAstFrontendError *second = b;
    if (c_ast_position_less(first->span.start, second->span.start)) return -1;
    return c_ast_position_less(second->span.start, first->span.start);
}

void c_ast_frontend_sort_errors(CAstFrontend *frontend) {
    sort_stable(frontend->errors.items, frontend->errors.len, sizeof *frontend->errors.items, compare_errors, NULL);
}
