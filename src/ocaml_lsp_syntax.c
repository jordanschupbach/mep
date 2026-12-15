#include "ocaml_lsp_syntax.h"

#include <string.h>

#include "base/map.h"
#include "base/sort.h"
#include "ocaml_lsp_source.h"

enum { MAX_SYNTAX_DIAGNOSTICS = 50 };

static void collect_diagnostics(TSNode node, StrView source, const StrView *lines, size_t line_count,
                                OcamlSyntaxDiagnostics *out) {
    const bool missing = ts_node_is_missing(node);
    if (missing || ts_node_is_error(node)) {
        OcamlSyntaxDiagnostic diagnostic = {
            .start = ts_node_start_point(node),
            .end = ts_node_end_point(node),
            .message = str_from_cstr("Syntax error"),
        };
        if (missing) {
            str_append_cstr(&diagnostic.message, ": missing `");
            str_append_cstr(&diagnostic.message, ts_node_type(node));
            str_push(&diagnostic.message, '`');
        } else {
            // Keep the squiggle on the first line of a multiline error.
            if (diagnostic.end.row > diagnostic.start.row && diagnostic.start.row < line_count) {
                diagnostic.end.row = diagnostic.start.row;
                diagnostic.end.column = (uint32_t)lines[diagnostic.start.row].len;
            }
            const StrView text = ocaml_lsp_node_text(node, source);
            if (text.len) {
                const bool truncated = text.len > 30;
                const size_t length = truncated ? 27 : text.len;
                str_append_cstr(&diagnostic.message, " near `");
                for (size_t i = 0; i < length; ++i)
                    str_push(&diagnostic.message, text.ptr[i] == '\n' ? ' ' : text.ptr[i]);
                if (truncated) str_append_cstr(&diagnostic.message, "...");
                str_push(&diagnostic.message, '`');
            }
        }
        array_push(out, diagnostic);
        return;
    }
    if (!ts_node_has_error(node)) return;
    const uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count && out->len < MAX_SYNTAX_DIAGNOSTICS; ++i)
        collect_diagnostics(ts_node_child(node, i), source, lines, line_count, out);
}

OcamlSyntaxDiagnostics ocaml_lsp_syntax_diagnostics(TSNode root, StrView source,
                                                    const StrView *lines, size_t line_count) {
    OcamlSyntaxDiagnostics out = {0};
    collect_diagnostics(root, source, lines, line_count, &out);
    return out;
}

void ocaml_lsp_syntax_diagnostics_free(OcamlSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

static bool fold_kind(const char *type) {
    static const char *const kinds[] = {
        "value_definition", "type_definition", "module_definition", "module_type_definition", "class_definition",
        "class_type_definition", "structure", "signature", "object_expression", "match_expression",
        "function_expression", "try_expression", "let_expression", "if_expression", "list_expression",
        "array_expression", "record_expression", "record_declaration", "variant_declaration",
        "parenthesized_expression", "fun_expression", "external", "value_specification", "exception_definition",
        "comment",
    };
    for (size_t i = 0; i < sizeof kinds / sizeof *kinds; ++i)
        if (!strcmp(type, kinds[i])) return true;
    return false;
}

static void collect_folds(TSNode node, IntMap *best) {
    const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    if (end.row > start.row) {
        const uint32_t last_line = end.row - (end.column == 0);
        const char *type = ts_node_type(node);
        if (last_line > start.row && fold_kind(type)) {
            bool added;
            OcamlSyntaxFold *fold = intmap_put(best, start.row, &added);
            if (added || fold->end_line < (int)last_line)
                *fold = (OcamlSyntaxFold){(int)start.row, (int)last_line, !strcmp(type, "comment")};
        }
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) collect_folds(ts_node_named_child(node, i), best);
}

static int compare_folds(const void *a, const void *b, void *context) {
    (void)context;
    const int first = ((const OcamlSyntaxFold *)a)->start_line;
    const int second = ((const OcamlSyntaxFold *)b)->start_line;
    return (first > second) - (first < second);
}

OcamlSyntaxFolds ocaml_lsp_syntax_folds(TSNode root) {
    OcamlSyntaxFolds out = {0};
    IntMap best;
    intmap_init(&best, sizeof(OcamlSyntaxFold));
    collect_folds(root, &best);
    array_reserve(&out, intmap_len(&best));
    for (size_t i = 0; i < intmap_len(&best); ++i)
        array_push(&out, *(const OcamlSyntaxFold *)intmap_value_at(&best, i));
    intmap_free(&best);
    sort_stable(out.items, out.len, sizeof *out.items, compare_folds, NULL);
    return out;
}
