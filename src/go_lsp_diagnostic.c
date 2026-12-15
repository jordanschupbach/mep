#include "go_lsp_diagnostic.h"

#include "base/sort.h"

void go_lsp_diags_free(GoLspDiagArray *diags) {
    for (size_t i = 0; i < diags->len; i++) {
        str_free(&diags->items[i].code);
        str_free(&diags->items[i].message);
    }
    array_free(diags);
}

void go_lsp_diag_push(GoLspDiagArray *diags, GoLspSourceRange range, GoLspDiagSeverity severity,
                      StrView code, StrView message, bool unnecessary, bool deprecated) {
    GoLspDiag diag = {range, severity, str_from(code), str_from(message), unnecessary, deprecated};
    array_push(diags, diag);
}

static int compare_position(const void *a, const void *b, void *ctx) {
    (void)ctx;
    GoLspSourceRange left = ((const GoLspDiag *)a)->range;
    GoLspSourceRange right = ((const GoLspDiag *)b)->range;
    if (left.line != right.line) return (left.line > right.line) - (left.line < right.line);
    return (left.col > right.col) - (left.col < right.col);
}

void go_lsp_diags_finish(GoLspDiagArray *diags, const GoLspSource *source) {
    const GoParseErrors *errors = &source->parse.errors;
    if (errors->len) {
        go_lsp_diags_free(diags);
        for (size_t i = 0; i < errors->len; i++) {
            const GoParseError *error = &errors->items[i];
            go_lsp_diag_push(diags, go_lsp_syntax_range(source, error), GO_LSP_DIAG_ERROR,
                             SV_LIT("syntax-error"), str_view(&error->message), false, false);
        }
    }
    sort_stable(diags->items, diags->len, sizeof(*diags->items), compare_position, NULL);
}

void go_lsp_diag_format(Str *out, StrView path, GoLspSourceRange range, int severity,
                        StrView code, StrView message) {
    const char *label = severity == GO_LSP_DIAG_ERROR ? "error"
                        : severity == GO_LSP_DIAG_WARNING ? "warning"
                        : severity == GO_LSP_DIAG_INFORMATION ? "info"
                        : "hint";
    str_clear(out);
    str_append(out, path);
    str_appendf(out, ":%lld:%lld: %s: ", (long long)range.line + 1, (long long)range.col + 1, label);
    str_append(out, message);
    str_append(out, SV_LIT(" ["));
    str_append(out, code);
    str_push(out, ']');
}

bool go_lsp_diag_fails(int severity) {
    return severity == GO_LSP_DIAG_ERROR || severity == GO_LSP_DIAG_WARNING;
}
