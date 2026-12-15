#include "php_lsp_syntax.h"

#include <stdio.h>
#include <string.h>

#ifndef _WIN32
#include <errno.h>
#include <unistd.h>
#endif

#include "base/sort.h"
#include "php_format.h"
#include "tree_sitter/api.h"

const TSLanguage *tree_sitter_php(void);

TSTree *php_lsp_parse(StrView source) {
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_php());
    TSTree *tree = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
    ts_parser_delete(parser);
    return tree;
}

static void collect_errors(TSNode node, const StrView *lines, size_t count, int depth, PhpSyntaxDiagnostics *out) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        const TSPoint point = ts_node_start_point(node);
        PhpSyntaxDiagnostic diag = {
            {(int)point.row, (int)point.column, (int)point.row, (int)point.column},
            "missing", str_from_cstr("syntax error: missing "),
        };
        str_append_cstr(&diag.message, ts_node_type(node));
        array_push(out, diag);
    } else if (ts_node_is_error(node)) {
        const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        const StrView line = count ? lines[start.row < count ? start.row : count - 1] : SV_LIT("");
        PhpSyntaxDiagnostic diag = {
            {(int)start.row, (int)start.column, (int)end.row, (int)end.column},
            "syntax-error", str_from_cstr("syntax error"),
        };
        if (start.row < end.row) {
            diag.range.end_line = diag.range.line;
            diag.range.end_col = (int)line.len;
        }
        const StrView near = sv_trim(sv_sub(line, start.column, 30));
        if (near.len) {
            str_append_cstr(&diag.message, " near `");
            str_append(&diag.message, near);
            str_push(&diag.message, '`');
        }
        array_push(out, diag);
    } else if (ts_node_has_error(node)) {
        const uint32_t children = ts_node_child_count(node);
        for (uint32_t i = 0; i < children; ++i) collect_errors(ts_node_child(node, i), lines, count, depth + 1, out);
    }
}

PhpSyntaxDiagnostics php_lsp_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count) {
    PhpSyntaxDiagnostics out = ARRAY_INIT;
    if (tree) collect_errors(ts_tree_root_node(tree), lines, count, 0, &out);
    return out;
}

void php_lsp_syntax_diagnostics_free(PhpSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

static int compare_folds(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const PhpSyntaxFold *x = a, *y = b;
    if (x->start_line != y->start_line) return x->start_line < y->start_line ? -1 : 1;
    if (x->end_line != y->end_line) return x->end_line > y->end_line ? -1 : 1;
    return 0;
}

static void add_import_fold(PhpSyntaxFolds *folds, int start, int end) {
    if (start >= 0 && start < end) array_push(folds, ((PhpSyntaxFold){start, end, "imports"}));
}

PhpSyntaxFolds php_lsp_folds(const PhpTokens *tokens) {
    typedef ARRAY(int) LineStack;
    LineStack stack = ARRAY_INIT;
    PhpSyntaxFolds out = ARRAY_INIT;
    int use_start = -1, use_end = -1;
    for (size_t i = 0; i < tokens->len; ++i) {
        const PhpToken *t = &tokens->items[i];
        if ((t->kind == PHP_TOK_COMMENT || t->kind == PHP_TOK_DOC_COMMENT) && t->end_line > t->line) {
            array_push(&out, ((PhpSyntaxFold){t->line, t->end_line, "comment"}));
            continue;
        }
        if (t->kind == PHP_TOK_KEYWORD && !t->col && sv_eq_ignore_ascii_case(t->text, SV_LIT("use"))) {
            if (use_start < 0 || t->line > use_end + 1) {
                add_import_fold(&out, use_start, use_end);
                use_start = t->line;
            }
            use_end = t->line;
        }
        if (t->kind != PHP_TOK_OPERATOR || t->text.len != 1) continue;
        const char c = t->text.ptr[0];
        if (c == '{' || c == '(' || c == '[') {
            array_push(&stack, t->line);
        } else if ((c == '}' || c == ')' || c == ']') && stack.len) {
            const int opening = array_pop(&stack);
            if (t->line - 1 > opening) array_push(&out, ((PhpSyntaxFold){opening, t->line - 1, ""}));
        }
    }
    array_free(&stack);
    add_import_fold(&out, use_start, use_end);
    sort_like_std(out.items, out.len, sizeof(*out.items), compare_folds, NULL);
    size_t kept = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (!kept || out.items[i].start_line != out.items[kept - 1].start_line) out.items[kept++] = out.items[i];
    }
    out.len = kept;
    return out;
}

void php_lsp_folds_free(PhpSyntaxFolds *folds) { array_free(folds); }

static Str join_lines(const StrView *lines, size_t count) {
    Str text = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&text, '\n');
        str_append(&text, lines[i]);
    }
    return text;
}

static StrView strip_last_cr(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line;
}

static void tail_edit(PhpTextEdits *edits, const StrView *lines, size_t count, const StrView *out, size_t out_count) {
    if (out_count == count || !count) return;
    const int last = (int)count - 1;
    const int col = (int)lines[count - 1].len;
    PhpTextEdit edit = {.range = {last, col, last, col}};
    if (out_count < count) {
        edit.range.line = (int)out_count - 1;
        edit.range.col = (int)out[out_count - 1].len;
    } else {
        for (size_t i = count; i < out_count; ++i) {
            str_push(&edit.text, '\n');
            str_append(&edit.text, out[i]);
        }
    }
    array_push(edits, edit);
}

PhpTextEdits php_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last, Str *error) {
    PhpTextEdits edits = ARRAY_INIT;
    Str text = join_lines(lines, count);
    const PhpFormatOptions options = {120, indent};
    PhpFormatResult result;
    php_format(str_view(&text), &options, &result);
    str_free(&text);
    if (!result.ok) {
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
        php_format_result_free(&result);
        return edits;
    }
    typedef ARRAY(StrView) Lines;
    Lines formatted = ARRAY_INIT;
    StrView rest = str_view(&result.text), line;
    while (sv_split_next(&rest, '\n', &line)) array_push(&formatted, strip_last_cr(line));
    const size_t common = formatted.len < count ? formatted.len : count;
    for (size_t i = 0; i < common; ++i) {
        const int row = (int)i;
        if (first >= 0 && (row < first || row > last)) continue;
        const StrView old = strip_last_cr(lines[i]);
        if (!sv_eq(old, formatted.items[i])) {
            const PhpTextEdit edit = {{row, 0, row, (int)old.len}, str_from(formatted.items[i])};
            array_push(&edits, edit);
        }
    }
    if (first < 0) tail_edit(&edits, lines, count, formatted.items, formatted.len);
    array_free(&formatted);
    php_format_result_free(&result);
    return edits;
}

void php_lsp_text_edits_free(PhpTextEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}

#ifndef _WIN32
static Str find_php(void) {
    StrView paths = sv_from_cstr(getenv("PATH")), dir;
    while (sv_split_next(&paths, ':', &dir)) {
        if (!dir.len) continue;
        Str candidate = str_from(dir);
        str_append_cstr(&candidate, "/php");
        if (access(str_cstr(&candidate), X_OK) == 0) return candidate;
        str_free(&candidate);
    }
    return (Str)STR_INIT;
}

static bool write_source(int fd, StrView source) {
    while (source.len) {
        const ssize_t written = write(fd, source.ptr, source.len);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        source = sv_tail(source, (size_t)written);
    }
    return true;
}

static void shell_quote(Str *command, StrView word) {
    str_push(command, '\'');
    for (size_t i = 0; i < word.len; ++i) {
        if (word.ptr[i] == '\'') str_append_cstr(command, "'\\''");
        else str_push(command, word.ptr[i]);
    }
    str_push(command, '\'');
}

static Str lint_output(StrView php, StrView source) {
    Str output = STR_INIT;
    char temporary[] = "/tmp/mep-php-lint-XXXXXX";
    const int fd = mkstemp(temporary);
    if (fd < 0) return output;
    const bool written = write_source(fd, source);
    close(fd);
    if (written) {
        Str command = STR_INIT;
        shell_quote(&command, php);
        str_append_cstr(&command, " -n -l -d display_errors=stderr ");
        shell_quote(&command, sv_from_cstr(temporary));
        str_append_cstr(&command, " 2>&1");
        FILE *process = popen(str_cstr(&command), "r");
        if (process) {
            char buffer[512];
            size_t count;
            while ((count = fread(buffer, 1, sizeof(buffer), process)) != 0) str_append_n(&output, buffer, count);
            pclose(process);
        }
        str_free(&command);
    }
    unlink(temporary);
    return output;
}

static size_t find_last(StrView text, StrView key) {
    if (text.len < key.len) return SV_NPOS;
    for (size_t i = text.len - key.len + 1; i-- > 0;) {
        if (sv_starts_with(sv_tail(text, i), key)) return i;
    }
    return SV_NPOS;
}
#endif

PhpSyntaxDiagnostics php_lsp_php_lint(const StrView *lines, size_t count) {
    PhpSyntaxDiagnostics out = ARRAY_INIT;
#ifndef _WIN32
    if (sv_eq_cstr(sv_from_cstr(getenv("MEP_PHP_LINT")), "0")) return out;
    Str php = find_php();
    if (!php.len) return out;
    Str source = join_lines(lines, count);
    Str output = lint_output(str_view(&php), str_view(&source));
    str_free(&source);
    str_free(&php);
    StrView rest = str_view(&output), line;
    while (sv_split_next(&rest, '\n', &line)) {
        const size_t error = sv_find(line, SV_LIT("error:"), 0);
        const size_t on_line = find_last(line, SV_LIT(" on line "));
        if (error == SV_NPOS || on_line == SV_NPOS) continue;
        Str number = str_from(sv_tail(line, on_line + 9));
        const long parsed = strtol(str_cstr(&number), NULL, 10);
        str_free(&number);
        size_t row = parsed > 0 ? (size_t)parsed - 1 : 0;
        if (!count) row = 0;
        else if (row >= count) row = count - 1;
        StrView message = sv_trim(sv_tail(line, error + 6));
        const size_t location = find_last(message, SV_LIT(" in /tmp/mep-php-lint-"));
        if (location != SV_NPOS) message = sv_sub(message, 0, location);
        PhpSyntaxDiagnostic diag = {
            {(int)row, 0, (int)row, count ? (int)lines[row].len : 0}, "php-lint", str_from_cstr("php -l: "),
        };
        str_append(&diag.message, message);
        array_push(&out, diag);
        break;
    }
    str_free(&output);
#else
    (void)lines;
    (void)count;
#endif
    return out;
}

enum { DIAGNOSTIC_ERROR = 1, DIAGNOSTIC_WARNING = 2, DIAGNOSTIC_INFORMATION = 3 };

Str php_lsp_format_diagnostic(StrView path, const PhpLspRange *range, int severity, StrView code, StrView message) {
    const char *word = "hint";
    switch (severity) {
        case DIAGNOSTIC_ERROR: word = "error"; break;
        case DIAGNOSTIC_WARNING: word = "warning"; break;
        case DIAGNOSTIC_INFORMATION: word = "info"; break;
    }
    Str text = str_from(path);
    str_appendf(&text, ":%lld:%lld: %s: ", (long long)range->line + 1, (long long)range->col + 1, word);
    str_append(&text, message);
    str_append_cstr(&text, " [");
    str_append(&text, code);
    str_push(&text, ']');
    return text;
}

bool php_lsp_diagnostic_fails(int severity) {
    return severity == DIAGNOSTIC_ERROR || severity == DIAGNOSTIC_WARNING;
}
