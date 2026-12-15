#include "perl_lsp_query.h"

#include <ctype.h>
#include <stdio.h>

#if !defined(_WIN32)
#include <unistd.h>

static Str find_perl(void) {
    StrView paths = sv_from_cstr(getenv("PATH")), dir;
    while (sv_split_next(&paths, ':', &dir)) {
        if (!dir.len) continue;
        Str path = str_from(dir);
        str_append_cstr(&path, "/perl");
        if (access(str_cstr(&path), X_OK) == 0) return path;
        str_free(&path);
    }
    return (Str)STR_INIT;
}

static void append_quoted(Str *command, StrView text) {
    str_push(command, '\'');
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] == '\'') str_append_cstr(command, "'\\''");
        else str_push(command, text.ptr[i]);
    }
    str_push(command, '\'');
}

static Str check_output(StrView perl, StrView path) {
    Str command = STR_INIT;
    append_quoted(&command, perl);
    str_append_cstr(&command, " -c ");
    append_quoted(&command, path);
    str_append_cstr(&command, " 2>&1");
    FILE *pipe = popen(str_cstr(&command), "r");
    str_free(&command);
    Str output = STR_INIT;
    if (pipe) {
        char buffer[512];
        size_t got;
        while ((got = fread(buffer, 1, sizeof(buffer), pipe)) > 0) str_append_n(&output, buffer, got);
        pclose(pipe);
    }
    return output;
}
#endif

PerlSyntaxDiagnostics perl_lsp_perl_check(StrView path, const StrView *lines, size_t count) {
    PerlSyntaxDiagnostics out = ARRAY_INIT;
#if !defined(_WIN32)
    if (!path.len || !sv_eq_cstr(sv_from_cstr(getenv("MEP_PERL_CHECK")), "1")) return out;
    Str perl = find_perl();
    if (!perl.len) return out;
    Str output = check_output(str_view(&perl), path);
    str_free(&perl);
    Str marker = str_from_cstr(" at ");
    str_append(&marker, path);
    str_append_cstr(&marker, " line ");
    StrView remaining = str_view(&output), line;
    while (sv_split_next(&remaining, '\n', &line)) {
        const size_t found = sv_find(line, str_view(&marker), 0);
        if (found == SV_NPOS) continue;
        const size_t start = found + marker.len;
        Str number_text = str_from(sv_tail(line, start));
        const long number = strtol(str_cstr(&number_text), NULL, 10);
        str_free(&number_text);
        if (number <= 0) continue;
        size_t end = start;
        while (end < line.len && isdigit((unsigned char)line.ptr[end])) ++end;
        Str message = str_from(sv_sub(line, 0, found));
        str_append(&message, sv_tail(line, end));
        StrView trimmed = str_view(&message);
        while (trimmed.len && (trimmed.ptr[trimmed.len - 1] == '.' || trimmed.ptr[trimmed.len - 1] == ' ')) --trimmed.len;
        const size_t index = count && (unsigned long)number > count ? count - 1 : (size_t)number - 1;
        const int row = count ? (int)index : 0;
        PerlSyntaxDiagnostic diag = {
            {row, 0, row, count ? (int)lines[index].len : 0}, "perl-c", str_from_cstr("perl -c: "),
        };
        str_append(&diag.message, sv_trim(trimmed));
        array_push(&out, diag);
        str_free(&message);
        break;
    }
    str_free(&marker);
    str_free(&output);
#else
    (void)path;
    (void)lines;
    (void)count;
#endif
    return out;
}

Str perl_lsp_format_diagnostic(StrView path, const PerlSyntaxDiagnostic *diag, const char *severity) {
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", diag->range.line + 1, diag->range.col + 1, severity);
    str_append(&out, str_view(&diag->message));
    str_appendf(&out, " [%s]", diag->code);
    return out;
}
