#include "julia_lsp_diagnostics.h"

#include "base/sort.h"

static StrView keep(Arena *arena, StrView text) {
    return text.len ? sv_make(arena_strndup(arena, text.ptr, text.len), text.len) : SV_LIT("");
}

void julia_lsp_diagnostics_init(JuliaLspDiagnosticsStore *store) {
    *store = (JuliaLspDiagnosticsStore){0};
    arena_init(&store->strings);
}

void julia_lsp_diagnostics_free(JuliaLspDiagnosticsStore *store) {
    array_free(&store->items);
    arena_free(&store->strings);
}

void julia_lsp_diagnostic_add(JuliaLspDiagnosticsStore *store, const JuliaLspSource *source,
                              uint32_t begin, uint32_t end, int severity, StrView code, StrView message,
                              bool unnecessary) {
    JuliaWireDiagnostic item = {
        .severity = severity, .code = keep(&store->strings, code), .message = keep(&store->strings, message),
        .unnecessary = unnecessary,
    };
    julia_lsp_source_position(source, begin, &item.range.line, &item.range.column);
    julia_lsp_source_position(source, end, &item.range.end_line, &item.range.end_column);
    array_push(&store->items, item);
}

void julia_lsp_diagnostics_parse(JuliaLspDiagnosticsStore *store, const JuliaLspSource *source,
                                 const JuliaDiagnostics *parsed) {
    for (size_t i = 0; i < parsed->len; ++i) {
        const JuliaDiagnostic *diag = &parsed->items[i];
        // JuliaSyntax reports one-based inclusive ranges.
        uint32_t begin = diag->first_byte > 0 ? (uint32_t)(diag->first_byte - 1) : 0;
        uint32_t end = diag->last_byte > 0 ? (uint32_t)diag->last_byte : 0;
        if (end < begin) end = begin;
        bool error = diag->level == JULIA_DIAG_ERROR;
        store->syntax_errors |= error;
        julia_lsp_diagnostic_add(store, source, begin, end, error ? 1 : 2,
                                 error ? SV_LIT("syntax-error") : SV_LIT("syntax-warning"),
                                 str_view(&diag->message), false);
    }
}

static int compare_positions(const void *a, const void *b, void *context) {
    (void)context;
    const JuliaWireRange *left = &((const JuliaWireDiagnostic *)a)->range;
    const JuliaWireRange *right = &((const JuliaWireDiagnostic *)b)->range;
    if (left->line != right->line) return left->line < right->line ? -1 : 1;
    return (left->column > right->column) - (left->column < right->column);
}

void julia_lsp_diagnostics_sort(JuliaLspDiagnosticsStore *store) {
    sort_stable(store->items.items, store->items.len, sizeof(*store->items.items), compare_positions, NULL);
}

void julia_lsp_diagnostics_copy(const JuliaLspDiagnosticsStore *store, JuliaWireResult *result) {
    result->count = store->items.len;
    result->data.diagnostics = NULL;
    if (!result->count) return;

    result->data.diagnostics = arena_alloc(&result->arena, xmul(result->count, sizeof(*store->items.items)));
    for (size_t i = 0; i < result->count; ++i) {
        JuliaWireDiagnostic item = store->items.items[i];
        item.code = keep(&result->arena, item.code);
        item.message = keep(&result->arena, item.message);
        result->data.diagnostics[i] = item;
    }
}


Str julia_lsp_first_syntax_error(StrView text) {
    JuliaParseResult parsed = {0};
    julia_parse(text, &parsed);
    Str message = STR_INIT;
    for (size_t i = 0; i < parsed.diagnostics.len; ++i) {
        const JuliaDiagnostic *diag = &parsed.diagnostics.items[i];
        if (diag->level != JULIA_DIAG_ERROR) continue;
        JuliaSourceIndex source;
        julia_source_init(&source, text);
        JuliaLineCol position = julia_source_location(&source, diag->first_byte);
        julia_source_free(&source);
        str_appendf(&message, "%d:%d: %s", position.line, position.column, str_cstr(&diag->message));
        break;
    }
    julia_parse_result_free(&parsed);
    return message;
}
