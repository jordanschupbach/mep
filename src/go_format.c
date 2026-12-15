// cmd/gofmt's processFile, parse and format (gofmt.go, internal.go).
// Copyright 2009 The Go Authors. All rights reserved.
// BSD-style license; the full notice is in go_parse.c.
#include "go_format.h"

#include "go_parse.h"
#include "go_printer.h"
#include "go_sort_imports.h"

typedef enum Fragment { WHOLE_FILE, DECLARATIONS, STATEMENTS } Fragment;

typedef struct FormatInput {
    GoParseResult ast;
    bool parsed;
    Str wrapper;
    int size;
    Fragment fragment;
} FormatInput;

static bool parse(StrView source, GoFormatResult *result, GoParseResult *ast) {
    str_clear(&result->error);
    result->error_line = 0;
    go_parse_file(source, (GoParseOptions){false, true, GO_PARSE_DEFAULT_MAX_NEST}, ast);
    if (!ast->errors.len) return true;
    const GoParseError *first = &ast->errors.items[0];
    str_set(&result->error, str_view(&first->message));
    result->error_line = first->line;
    go_parse_result_free(ast);
    return false;
}

static FormatInput parse_input(StrView source, GoFormatResult *result) {
    FormatInput input = {.size = (int)source.len};
    input.parsed = parse(source, result, &input.ast);
    if (input.parsed || sv_find(str_view(&result->error), SV_LIT("expected 'package'"), 0) == SV_NPOS) return input;

    str_set(&input.wrapper, SV_LIT("package p;"));
    str_append(&input.wrapper, source);
    input.size = (int)input.wrapper.len;
    input.parsed = parse(str_view(&input.wrapper), result, &input.ast);
    if (input.parsed) {
        input.fragment = DECLARATIONS;
        return input;
    }
    if (sv_find(str_view(&result->error), SV_LIT("expected declaration"), 0) == SV_NPOS) return input;

    str_set(&input.wrapper, SV_LIT("package p; func _() {"));
    str_append(&input.wrapper, source);
    str_append(&input.wrapper, SV_LIT("\n\n}"));
    input.size = (int)input.wrapper.len;
    input.parsed = parse(str_view(&input.wrapper), result, &input.ast);
    input.fragment = STATEMENTS;
    return input;
}

static bool print(FormatInput *input, int indent, Str *out, Str *error) {
    GoParseResult *ast = &input->ast;
    GoLineTable lines = {ast->lines.items, ast->lines.len, input->size};
    const GoPrintConfig config = {GO_PRINT_USE_SPACES | GO_PRINT_TAB_INDENT | GO_PRINT_NORMALIZE_NUMBERS, 8, indent};
    go_sort_imports(&lines, ast->file);
    ast->lines.len = lines.count;
    return go_print_file(config, lines.starts, lines.count, lines.size, ast->file, out, error);
}

static bool is_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

static int fragment_indent(StrView source, size_t *leading) {
    size_t pos = 0;
    *leading = 0;
    while (pos < source.len && is_space(source.ptr[pos])) {
        if (source.ptr[pos] == '\n') *leading = pos + 1;
        ++pos;
    }
    int tabs = 0;
    bool has_space = false;
    for (size_t i = *leading; i < pos; ++i) {
        if (source.ptr[i] == ' ') has_space = true;
        else if (source.ptr[i] == '\t') ++tabs;
    }
    return tabs == 0 && has_space ? 1 : tabs;
}

static bool fragment_body(Fragment fragment, StrView printed, int indent, StrView *body) {
    if (fragment == DECLARATIONS) {
        if (indent < 0) return false;
        const size_t skip = (size_t)indent + SV_LIT("package p\n").len;
        if (skip > printed.len) return false;
        *body = go_unicode_trim_space(sv_tail(printed, skip));
        return true;
    }
    const size_t tabs = indent > 0 ? (size_t)indent : 0;
    const size_t skip = 2 * tabs + SV_LIT("package p\n\nfunc _() {").len;
    if (skip > printed.len || printed.len - skip < 2) return false;
    *body = go_unicode_trim_space(sv_sub(printed, skip, printed.len - skip - 2));
    return true;
}

static bool format_fragment(StrView source, FormatInput *input, GoFormatResult *result) {
    size_t leading;
    const int indent = fragment_indent(source, &leading);
    const int print_indent = indent - (input->fragment == STATEMENTS);
    Str printed = STR_INIT;
    bool ok = print(input, print_indent, &printed, &result->error);
    if (ok) {
        StrView body;
        ok = fragment_body(input->fragment, str_view(&printed), print_indent, &body);
        if (!ok) {
            str_set(&result->error, SV_LIT("cannot format this fragment"));
        } else if (!body.len) {
            str_set(&result->text, source);
        } else {
            str_set(&result->text, sv_sub(source, 0, leading));
            for (int i = 0; i < indent; ++i) str_push(&result->text, '\t');
            str_append(&result->text, body);
            size_t trailing = source.len;
            while (trailing && is_space(source.ptr[trailing - 1])) --trailing;
            str_append(&result->text, sv_tail(source, trailing));
        }
    }
    str_free(&printed);
    return ok;
}

static bool format_file(FormatInput *input, GoFormatResult *result) {
    if (!print(input, 0, &result->text, &result->error)) return false;
    GoParseResult check;
    if (!parse(str_view(&result->text), result, &check)) {
        str_insert(&result->error, 0, SV_LIT("internal error: the formatted text does not parse: "));
        return false;
    }
    go_parse_result_free(&check);
    return true;
}

void go_format(StrView source, GoFormatResult *result) {
    GoFormatResult next = {0};
    FormatInput input = parse_input(source, &next);
    next.ok = input.parsed && (input.fragment == WHOLE_FILE ? format_file(&input, &next)
                                                           : format_fragment(source, &input, &next));
    go_parse_result_free(&input.ast);
    str_free(&input.wrapper);
    if (!next.ok) str_set(&next.text, source);
    go_format_result_free(result);
    *result = next;
}

void go_format_result_free(GoFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (GoFormatResult){0};
}
