#include "perl_lsp_syntax.h"

#include <string.h>
#include <tree_sitter/api.h>

#include "base/sort.h"
#include "perl_format.h"
#include "pl_dialect.h"

extern const TSLanguage *tree_sitter_perl(void);

typedef ARRAY(TSNode) Nodes;

typedef struct Delimiter {
    TSNode node;
    char opener;
    bool c_for;
} Delimiter;

typedef ARRAY(Delimiter) Delimiters;

static PerlLspRange node_range(TSNode node) {
    const TSPoint a = ts_node_start_point(node), b = ts_node_end_point(node);
    return (PerlLspRange){(int)a.row, (int)a.column, (int)b.row, (int)b.column};
}

static void collect_leaves(TSNode root, Nodes *leaves) {
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    for (;;) {
        const TSNode node = ts_tree_cursor_current_node(&cursor);
        if (ts_tree_cursor_goto_first_child(&cursor)) continue;
        array_push(leaves, node);
        if (leaves->len >= 20000) break;
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                ts_tree_cursor_delete(&cursor);
                return;
            }
        }
    }
    ts_tree_cursor_delete(&cursor);
}

static bool delimiter_error(TSNode node, size_t source_len, PerlSyntaxDiagnostic *diag) {
    Nodes leaves = {0};
    Delimiters stack = {0};
    collect_leaves(node, &leaves);
    TSNode culprit = {0};
    for (size_t i = 0; i < leaves.len; ++i) {
        const TSNode leaf = leaves.items[i];
        const char *type = ts_node_type(leaf);
        if (!strcmp(type, "(") || !strcmp(type, "[") || !strcmp(type, "{")) {
            const char *previous = i ? ts_node_type(leaves.items[i - 1]) : "";
            const Delimiter opener = {leaf, type[0], !strcmp(previous, "for") || !strcmp(previous, "foreach")};
            array_push(&stack, opener);
            continue;
        }
        const Delimiter *top = stack.len ? &stack.items[stack.len - 1] : NULL;
        if (!strcmp(type, ")") || !strcmp(type, "]") || !strcmp(type, "}")) {
            const char want = type[0] == ')' ? '(' : type[0] == ']' ? '[' : '{';
            if (top && top->opener == want) {
                --stack.len;
                continue;
            }
            culprit = leaf;
            diag->message = str_printf("syntax error: unexpected `%s`", type);
            break;
        }
        if (!strcmp(type, ";") && top && top->opener != '{' && !top->c_for) {
            culprit = leaf;
            diag->message = str_printf("syntax error: unexpected `;` inside `%c`", top->opener);
            break;
        }
    }
    if (ts_node_is_null(culprit) && stack.len && ts_node_end_byte(node) >= source_len) {
        const Delimiter *top = &stack.items[stack.len - 1];
        culprit = top->node;
        diag->message = str_printf("syntax error: unclosed `%c`", top->opener);
    }
    array_free(&stack);
    array_free(&leaves);
    if (ts_node_is_null(culprit)) return false;
    diag->range = node_range(culprit);
    return true;
}

static void diagnostic_walk(TSNode node, size_t source_len, const StrView *lines, size_t count, int depth,
                            PerlSyntaxDiagnostics *out) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        const TSPoint point = ts_node_start_point(node);
        const int row = (int)point.row, col = (int)point.column;
        const PerlSyntaxDiagnostic diag = {
            .range = {row, col, row, col},
            .code = "missing",
            .message = str_printf("syntax error: missing `%s`", ts_node_type(node)),
        };
        array_push(out, diag);
        return;
    }
    if (ts_node_is_error(node)) {
        PerlSyntaxDiagnostic diag = {.code = "syntax-error"};
        if (!delimiter_error(node, source_len, &diag)) {
            diag.range = node_range(node);
            const TSPoint start = ts_node_start_point(node);
            const size_t row = start.row < count ? start.row : count ? count - 1 : 0;
            const StrView line = count ? lines[row] : SV_LIT("");
            if (diag.range.end_line > diag.range.line) {
                diag.range.end_line = diag.range.line;
                diag.range.end_col = (int)line.len;
            }
            const StrView near = sv_trim(sv_sub(line, start.column, 30));
            diag.message = str_from_cstr("syntax error");
            if (near.len) {
                str_append_cstr(&diag.message, " near `");
                str_append(&diag.message, near);
                str_push(&diag.message, '`');
            }
        }
        array_push(out, diag);
        return;
    }
    if (!ts_node_has_error(node)) return;
    const uint32_t children = ts_node_child_count(node);
    for (uint32_t i = 0; i < children; ++i) {
        diagnostic_walk(ts_node_child(node, i), source_len, lines, count, depth + 1, out);
    }
}

PerlSyntaxDiagnostics perl_lsp_syntax_diagnostics(const TSTree *tree, StrView source,
                                                   const StrView *lines, size_t count) {
    PerlSyntaxDiagnostics out = {0};
    if (tree) diagnostic_walk(ts_tree_root_node(tree), source.len, lines, count, 0, &out);
    return out;
}

void perl_lsp_syntax_diagnostics_free(PerlSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

typedef struct FoldRun {
    int start, end;
    const char *kind;
} FoldRun;

static void add_fold(PerlSyntaxFolds *folds, int start, int end, const char *kind) {
    if (start < 0 || end <= start) return;
    const PerlSyntaxFold fold = {start, end, kind};
    array_push(folds, fold);
}

static void add_run_line(PerlSyntaxFolds *folds, FoldRun *run, int line) {
    if (line != run->end + 1) {
        add_fold(folds, run->start, run->end, run->kind);
        run->start = line;
    }
    run->end = line;
}

static bool fold_node(TSNode node, FoldRun *comments, FoldRun *imports, PerlSyntaxFolds *out) {
    const char *type = ts_node_type(node);
    const TSPoint end = ts_node_end_point(node);
    const int a = (int)ts_node_start_point(node).row, b = (int)end.row;
    if (!strcmp(type, "comment")) {
        add_run_line(out, comments, a);
        return false;
    }
    if (!strcmp(type, "use_statement") && a == b) add_run_line(out, imports, a);
    if (!strcmp(type, "pod")) {
        add_fold(out, a, b > a && end.column == 0 ? b - 1 : b, "comment");
        return false;
    }
    if (!strcmp(type, "heredoc_content")) {
        if (b - 1 > a) add_fold(out, a > 0 ? a - 1 : a, b - 1, "");
        return false;
    }
    if (!strcmp(type, "block") || !strcmp(type, "anonymous_array_expression") ||
        !strcmp(type, "anonymous_hash_expression") || !strcmp(type, "list_expression")) {
        add_fold(out, a, b - 1, "");
    }
    return true;
}

static int fold_order(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const PerlSyntaxFold *left = a, *right = b;
    if (left->start_line != right->start_line) return left->start_line < right->start_line ? -1 : 1;
    return (left->end_line < right->end_line) - (left->end_line > right->end_line);
}

PerlSyntaxFolds perl_lsp_syntax_folds(const TSTree *tree) {
    PerlSyntaxFolds out = {0};
    if (!tree) return out;
    FoldRun comments = {-1, -2, "comment"}, imports = {-1, -2, "imports"};
    TSTreeCursor cursor = ts_tree_cursor_new(ts_tree_root_node(tree));
    for (;;) {
        const TSNode node = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_named(node) && fold_node(node, &comments, &imports, &out) &&
            ts_tree_cursor_goto_first_child(&cursor)) continue;
        if (ts_tree_cursor_goto_next_sibling(&cursor)) continue;
        bool next = false;
        while (ts_tree_cursor_goto_parent(&cursor)) {
            if (ts_tree_cursor_goto_next_sibling(&cursor)) {
                next = true;
                break;
            }
        }
        if (!next) break;
    }
    ts_tree_cursor_delete(&cursor);
    add_fold(&out, comments.start, comments.end, comments.kind);
    add_fold(&out, imports.start, imports.end, imports.kind);
    sort_like_std(out.items, out.len, sizeof(*out.items), fold_order, NULL);
    size_t unique = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (!unique || out.items[unique - 1].start_line != out.items[i].start_line) {
            out.items[unique++] = out.items[i];
        }
    }
    out.len = unique;
    return out;
}

static StrView strip_cr(StrView line) {
    if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
    return line;
}

static void append_format_error(Str *error, StrView source, const StrView *lines, size_t count,
                                const PerlFormatResult *result) {
    int line = result->error_line;
    if (line > 0) {
        TSParser *parser = ts_parser_new();
        ts_parser_set_language(parser, tree_sitter_perl());
        TSTree *tree = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
        PerlSyntaxDiagnostics diag = perl_lsp_syntax_diagnostics(tree, source, lines, count);
        if (tree) ts_tree_delete(tree);
        ts_parser_delete(parser);
        if (diag.len) {
            line = diag.items[0].range.line + 1;
            str_appendf(error, "line %d: ", line);
            str_append(error, str_view(&diag.items[0].message));
            str_append_cstr(error, ": not formatted");
        }
        perl_lsp_syntax_diagnostics_free(&diag);
        if (error->len) return;
        str_appendf(error, "line %d: ", line);
    }
    str_append(error, str_view(&result->error));
}

PerlFormatEdits perl_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last, Str *error) {
    PerlFormatEdits edits = {0};
    str_clear(error);
    Str source = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    if (strcmp(pl_dialect(str_view(&source)), "perl")) {
        str_append_cstr(error, "this file reads as Prolog, not Perl: not formatted");
        str_free(&source);
        return edits;
    }
    const PerlFormatOptions options = {.width = 100, .indent = indent > 0 && indent <= 16 ? indent : 0};
    PerlFormatResult result;
    perl_format(str_view(&source), &options, &result);
    if (!result.ok) {
        append_format_error(error, str_view(&source), lines, count, &result);
    } else {
        StrView text = str_view(&result.text), line;
        size_t i = 0;
        while (sv_split_next(&text, '\n', &line)) {
            line = strip_cr(line);
            if (!line.len && !text.ptr && !(count && !lines[count - 1].len)) break;
            if (i < count && (first < 0 || ((int)i >= first && (int)i <= last)) &&
                !sv_eq(strip_cr(lines[i]), line)) {
                const PerlFormatEdit edit = {.range = {(int)i, 0, (int)i, (int)lines[i].len}, .text = str_from(line)};
                array_push(&edits, edit);
            }
            ++i;
        }
        if (first < 0 && i && i < count) {
            const PerlFormatEdit edit = {.range = {(int)(i - 1), (int)lines[i - 1].len,
                                                   (int)(count - 1), (int)lines[count - 1].len}};
            array_push(&edits, edit);
        }
    }
    str_free(&source);
    perl_format_result_free(&result);
    return edits;
}

void perl_lsp_format_edits_free(PerlFormatEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}
