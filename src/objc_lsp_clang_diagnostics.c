#include "objc_lsp_clang_diagnostics.h"

#include <limits.h>

#include "objc_lsp_doc.h"
#include "objc_lsp_lex.h"

static int coordinate(StrView text) {
    Str copy = str_from(text);
    const long value = strtol(str_cstr(&copy), NULL, 10);
    str_free(&copy);
    if (value <= 0) return 0;
    return value < INT_MAX ? (int)value : INT_MAX;
}

ObjcClangDiagnostics objc_clang_diagnostics(StrView output, const StrView *lines, size_t count) {
    ObjcClangDiagnostics out = ARRAY_INIT;
    if (!count) return out;
    StrView line;
    while (sv_split_next(&output, '\n', &line)) {
        const StrView prefix = SV_LIT("<stdin>:");
        if (!sv_starts_with(line, prefix)) continue;
        const size_t first = sv_find_char(line, ':', prefix.len);
        if (first == SV_NPOS) continue;
        const size_t second = sv_find_char(line, ':', first + 1);
        if (second == SV_NPOS) continue;
        StrView rest = objc_trim_whitespace(sv_tail(line, second + 1));
        ObjcSeverity severity;
        if (sv_starts_with(rest, SV_LIT("error:")) || sv_starts_with(rest, SV_LIT("fatal error:")))
            severity = OBJC_ERROR;
        else if (sv_starts_with(rest, SV_LIT("warning:")))
            severity = OBJC_WARNING;
        else continue;
        const int row = coordinate(sv_sub(line, prefix.len, first - prefix.len));
        if (!row) continue;
        const int column = coordinate(sv_sub(line, first + 1, second - first - 1));
        const size_t index = (size_t)(row - 1) < count ? (size_t)(row - 1) : count - 1;
        const int start = column ? column - 1 : 0;
        const StrView source = lines[index];
        size_t end = (size_t)start;
        while (end < source.len && end < INT_MAX && objc_ident_char((unsigned char)source.ptr[end])) ++end;
        if (end == (size_t)start) ++end;

        rest = objc_trim_whitespace(sv_tail(rest, sv_find_char(rest, ':', 0) + 1));
        const ObjcClangDiagnostic diagnostic = {
            (int)index, start, (int)end, severity, rest,
            sv_find(rest, SV_LIT("unused"), 0) != SV_NPOS,
            sv_find(rest, SV_LIT("deprecated"), 0) != SV_NPOS,
        };
        array_push(&out, diagnostic);
    }
    return out;
}

Str objc_diagnostic_text(StrView path, int line, int col, ObjcSeverity severity, StrView message, StrView code) {
    const char *label = severity == OBJC_ERROR ? "error" : severity == OBJC_WARNING ? "warning" :
                        severity == OBJC_INFO ? "info" : "hint";
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)line + 1, (long long)col + 1, label);
    str_append(&text, message);
    str_append_cstr(&text, " [");
    str_append(&text, code);
    str_push(&text, ']');
    return text;
}

bool objc_diagnostic_fails(ObjcSeverity severity) {
    return severity == OBJC_ERROR || severity == OBJC_WARNING;
}
