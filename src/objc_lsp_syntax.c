#include "objc_lsp_syntax.h"

#include "base/mem.h"
#include "objc_lsp_doc.h"

const TSLanguage *tree_sitter_objc(void);

TSTree *objc_syntax_parse(StrView source) {
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_objc());
    TSTree *tree = ts_parser_parse_string(parser, NULL, source.ptr, (uint32_t)source.len);
    ts_parser_delete(parser);
    return tree;
}

ObjcParsedSource objc_parse_source(const StrView *lines, size_t count) {
    ObjcParsedSource source = {.line_count = count ? count : 1};
    source.lines = xcalloc(source.line_count, sizeof *source.lines);
    source.line_offsets = xcalloc(source.line_count, sizeof *source.line_offsets);
    for (size_t i = 0; i < count; ++i) {
        StrView line = lines[i];
        if (line.len && line.ptr[line.len - 1] == '\r') --line.len;
        if (i) str_push(&source.text, '\n');
        source.line_offsets[i] = source.text.len;
        source.lines[i].len = line.len;
        str_append(&source.text, line);
    }
    const char *text = str_cstr(&source.text);
    for (size_t i = 0; i < source.line_count; ++i) source.lines[i].ptr = text + source.line_offsets[i];
    source.lex = objc_lex(str_view(&source.text));
    source.tree = objc_syntax_parse(str_view(&source.text));
    return source;
}

void objc_parsed_source_free(ObjcParsedSource *source) {
    if (source->tree) ts_tree_delete(source->tree);
    objc_lex_free(&source->lex);
    free(source->lines);
    free(source->line_offsets);
    str_free(&source->text);
    *source = (ObjcParsedSource){0};
}

const ObjcToken *objc_parsed_token(const ObjcParsedSource *source, int index) {
    if (index < 0 || (size_t)index >= source->lex.significant.len) return NULL;
    return &source->lex.tokens.items[source->lex.significant.items[index]];
}

static void walk(TSNode node, int depth, const StrView *lines, size_t count, ObjcSyntaxDiagnostics *out) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        const TSPoint point = ts_node_start_point(node);
        const char *type = ts_node_type(node);
        if (type[0] == '_' && type[1]) ++type;
        ObjcSyntaxDiagnostic diagnostic = {
            (int)point.row, (int)point.column, (int)point.row, (int)point.column,
            "missing", str_printf("syntax error: missing %s", type),
        };
        array_push(out, diagnostic);
        return;
    }
    if (ts_node_is_error(node)) {
        const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        const StrView line = count ? lines[start.row < count ? start.row : count - 1] : SV_LIT("");
        ObjcSyntaxDiagnostic diagnostic = {
            (int)start.row, (int)start.column, (int)end.row, (int)end.column, "syntax-error", STR_INIT,
        };
        if (diagnostic.end_line > diagnostic.line) {
            diagnostic.end_line = diagnostic.line;
            diagnostic.end_col = (int)line.len;
        }
        const StrView near = objc_trim_whitespace(sv_sub(line, start.column, 30));
        diagnostic.message = str_from_cstr("syntax error");
        if (near.len) {
            str_append_cstr(&diagnostic.message, " near `");
            str_append(&diagnostic.message, near);
            str_push(&diagnostic.message, '`');
        }
        array_push(out, diagnostic);
        return;
    }
    if (!ts_node_has_error(node)) return;
    const uint32_t children = ts_node_child_count(node);
    for (uint32_t i = 0; i < children && out->len < 100; ++i)
        walk(ts_node_child(node, i), depth + 1, lines, count, out);
}

ObjcSyntaxDiagnostics objc_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count) {
    ObjcSyntaxDiagnostics out = ARRAY_INIT;
    if (tree) walk(ts_tree_root_node(tree), 0, lines, count, &out);
    return out;
}

void objc_syntax_diagnostics_free(ObjcSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}
