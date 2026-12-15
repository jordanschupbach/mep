#include "fortran_lsp_diagnostics.h"

#include "fortran_parse_source.h"
#include "fortran_parse_tokens.h"

void fortran_diagnostics_add(FortranDiagnostics *diagnostics, const FortranLintDiag *diag) {
    FortranDiagnosticRecord record = {
        .diag = *diag, .code = str_from(diag->code), .message = str_from(diag->message),
        .ordinal = diagnostics->len,
    };
    record.diag.code = str_view(&record.code);
    record.diag.message = str_view(&record.message);
    array_push(diagnostics, record);
}

static int compare_diagnostics(const void *left, const void *right) {
    const FortranDiagnosticRecord *a = left, *b = right;
    if (a->diag.pos.line != b->diag.pos.line) return a->diag.pos.line < b->diag.pos.line ? -1 : 1;
    if (a->diag.pos.col != b->diag.pos.col) return a->diag.pos.col < b->diag.pos.col ? -1 : 1;
    return (a->ordinal > b->ordinal) - (a->ordinal < b->ordinal);
}

void fortran_diagnostics_sort(FortranDiagnostics *diagnostics) {
    if (diagnostics->len > 1) {
        qsort(diagnostics->items, diagnostics->len, sizeof *diagnostics->items, compare_diagnostics);
    }
}

void fortran_diagnostics_free(FortranDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; i++) {
        str_free(&diagnostics->items[i].code);
        str_free(&diagnostics->items[i].message);
    }
    array_free(diagnostics);
}

Str fortran_diagnostic_format(StrView path, const FortranLintDiag *d) {
    const char *severity = d->severity == 1 ? "error" : d->severity == 2 ? "warning" :
                           d->severity == 3 ? "info" : "hint";
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", d->pos.line + 1, d->pos.col + 1, severity);
    str_append(&out, d->message);
    str_append_cstr(&out, " [");
    str_append(&out, d->code);
    str_push(&out, ']');
    return out;
}

bool fortran_diagnostic_fails(int severity) {
    return severity == 1 || severity == 2;
}

static Str check_text(int line, StrView message) {
    int display_line = sv_starts_with(message, SV_LIT("Unexpected end of file")) ? 0 : line + 1;
    Str out = str_printf("%d: ", display_line);
    str_append(&out, message);
    return out;
}

Str fortran_diagnostic_check_source(StrView text, StrView path) {
    Str bytes = fortran_decode_source(text);
    StrList lines = fortran_source_lines(str_view(&bytes));
    str_free(&bytes);
    FortranParsedSource source = {0};
    fortran_source_read(&lines, (FortranReaderOptions){fortran_path_fixed_form(path), 72, 0}, &source);
    Str result = {0};
    if (source.diagnostics.len) {
        const FortranParsedSourceDiag *diag = &source.diagnostics.items[0];
        result = check_text(diag->pos.line, str_view(&diag->message));
    }
    fortran_source_free(&source);
    strlist_free(&lines);
    return result;
}
