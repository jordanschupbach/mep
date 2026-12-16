#include "dart_lsp_internal.h"
#include "indexed_lsp_diagnostics.h"
#include "indexed_lsp_scan.h"
#include "base/fs.h"
#include <limits.h>
IndexedDiagnostics indexed_diagnostics(IndexedQuery q) {
    return indexed_syntax(q.arena, q.doc->lines, q.doc->tree);
}
#ifndef _WIN32
static int number(StrView s) {
    if (!s.len) return 0;
    long n = strtol(s.ptr, NULL, 10);
    return n < 0 ? 0 : n > INT_MAX ? INT_MAX : (int)n;
}
static IndexedDiagnostics machine_output(Arena *a, StrView result, const Str *file, StrView source) {
    IndexedDiagnostics out = {0};
    Str real = indexed_real(str_cstr(file));
    IndexedStrings lines = indexed_lines(a, source);
    StrView line;
    while (out.len < 100 && sv_split_next(&result, '\n', &line)) {
        StrView fields[7];
        size_t i = 0;
        while (i < 7 && sv_split_next(&line, '|', &fields[i]))
            i++;
        if (i != 7 || !line.ptr || (!sv_eq(fields[3], str_view(file)) && !sv_eq(fields[3], str_view(&real)))) continue;
        int row = min_int(max_int(0, number(fields[4]) - 1), (int)lines.len - 1);
        int col = max_int(0, number(fields[5]) - 1), length = number(fields[6]), width = (int)lines.items[row].len;
        int end = col + min_int(length, max_int(0, width - col));
        StrView code = indexed_lower(a, fields[2]);
        IndexedDiagnostic d = {.range = {row, col, row, end},
                               .severity = sv_eq_cstr(fields[0], "ERROR")     ? 1
                                           : sv_eq_cstr(fields[0], "WARNING") ? 2
                                                                              : 3,
                               .code = code,
                               .message = line,
                               .unnecessary =
                                   sv_find(code, SV_LIT("unused"), 0) != SV_NPOS || sv_eq_cstr(code, "dead_code"),
                               .deprecated = sv_find(code, SV_LIT("deprecated"), 0) != SV_NPOS};
        arena_push(a, &out, d);
    }
    str_free(&real);
    return out;
}
#endif
IndexedDiagnostics indexed_lint(Arena *a, StrView source, StrView path, bool *ran) {
    (void)source;
    IndexedDiagnostics out = {0};
    if (ran) *ran = false;
#ifdef _WIN32
    (void)a;
    (void)path;
#else
    const char *off = getenv("MEP_DART_LINT");
    if (!path.len || (off && !strcmp(off, "0"))) return out;
    Str exe = dart_exe();
    if (!exe.len) return out;
    Str file = indexed_absolute(path), disk = {0}, result = {0};
    if (fs_is_file(str_cstr(&file)) && fs_read_file(str_cstr(&file), &disk)) {
        char *args[] = {exe.ptr, "analyze", "--format=machine", file.ptr, NULL};
        int status = indexed_capture(NULL, args, &result);
        if (status >= 0 && status <= 3) {
            if (ran) *ran = true;
            out = machine_output(a, indexed_take(a, &result), &file, str_view(&disk));
        }
    }
    str_free(&disk);
    str_free(&result);
    str_free(&file);
    str_free(&exe);
#endif
    return out;
}
static bool available(void) {
    Str exe = dart_exe();
    bool ok = exe.len != 0;
    str_free(&exe);
    return ok;
}
#ifndef _WIN32
static void format_error(Str *error, StrView name, StrView err) {
    StrView rest = err, line;
    str_set(error, SV_LIT("dart format: "));
    while (sv_split_next(&rest, '\n', &line)) {
        if (!sv_starts_with(line, SV_LIT("line "))) continue;
        Str of = str_from_cstr(" of ");
        str_append(&of, name);
        size_t pos = sv_find(line, str_view(&of), 0);
        str_append(error, sv_sub(line, 0, pos));
        if (pos != SV_NPOS) str_append(error, sv_tail(line, pos + of.len));
        str_free(&of);
        return;
    }
    StrView first = sv_trim(sv_sub(err, 0, sv_find_char(err, '\n', 0)));
    str_append(error, first.len ? first : SV_LIT("failed"));
}
#endif
static Str format_text(StrView source, StrView path, int indent, int *line, Str *error) {
    (void)indent;
    *line = 0;
    Str result = {0};
#ifdef _WIN32
    (void)path;
    (void)source;
    str_set(error, SV_LIT("dart format is not available on this platform"));
#else
    Str exe = dart_exe();
    if (!exe.len) {
        str_set(error, SV_LIT("dart format: no dart executable on PATH (or in MEP_DART)"));
        return result;
    }
    FILE *in = tmpfile(), *err = tmpfile();
    if (!in || !err || fwrite(source.ptr, 1, source.len, in) != source.len || fseek(in, 0, SEEK_SET)) {
        str_set(error, SV_LIT("dart format: cannot create a temporary directory"));
    } else {
        Str name = path.len ? indexed_absolute(path) : str_from_cstr("input.dart");
        Str flag = str_from_cstr("--stdin-name=");
        str_append(&flag, str_view(&name));
        char *args[] = {exe.ptr, "format", flag.ptr, NULL};
        int status = indexed_redirect(NULL, args, &result, fileno(in), fileno(err));
        if (status != 0) {
            rewind(err);
            char buf[4096];
            size_t n;
            Str msg = {0};
            while ((n = fread(buf, 1, sizeof(buf), err)))
                str_append_n(&msg, buf, n);
            format_error(error, str_view(&name), str_view(&msg));
            str_free(&msg);
            str_free(&result);
        }
        str_free(&name);
        str_free(&flag);
    }
    if (in) fclose(in);
    if (err) fclose(err);
    str_free(&exe);
#endif
    return result;
}
const IndexedFormatter indexed_formatter = {available, indexed_format_edits, format_text};
