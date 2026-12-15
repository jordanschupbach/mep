#include "r_lsp_signature.h"

#include "r_lsp_analyze.h"
#include "r_lsp_cursor.h"

#include <ctype.h>

static StrView trim(StrView text) {
    size_t start = 0;
    while (start < text.len && isspace((unsigned char)text.ptr[start])) ++start;
    while (text.len > start && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return sv_tail(text, start);
}

StrView r_lsp_first_line(const StrView *lines, size_t count, RLexRange range) {
    if (range.line < 0 || (size_t)range.line >= count) return (StrView){0};
    StrView line = lines[range.line];
    size_t start = (size_t)range.col < line.len ? (size_t)range.col : line.len;
    size_t end = range.end_line == range.line && (size_t)range.end_col < line.len ? (size_t)range.end_col : line.len;
    return trim(sv_sub(line, start, end - start));
}

Str r_lsp_ellipsize(StrView text, size_t width) {
    if (text.len <= width) return str_from(text);
    if (width < 3) return str_from(sv_sub(text, 0, width));
    Str result = str_from(sv_sub(text, 0, width - 3));
    str_append(&result, SV_LIT("..."));
    return result;
}

Str r_lsp_builtin_signature(const RLspFunctionEntry *entry) {
    return str_printf("%s(%s)", entry->name, entry->params);
}

Str r_lsp_roxygen_title(const RAst *ast, int line) {
    Str result = {0};
    for (int at = line - 1; at >= 0; --at) {
        const RLexComment *comment = NULL;
        for (size_t i = 0; i < ast->comments.len; ++i) {
            const RLexComment *candidate = &ast->comments.items[i];
            if (candidate->roxygen && candidate->range.line == at) {
                comment = candidate;
                break;
            }
        }
        if (!comment) break;
        StrView text = str_view(&comment->text);
        size_t start = 0;
        while (start < text.len && (text.ptr[start] == '#' || text.ptr[start] == '\'')) ++start;
        text = trim(sv_tail(text, start));
        if (!text.len || text.ptr[0] == '@') continue;
        Str title = str_from(text);
        if (result.len) {
            str_push(&title, '\n');
            str_append(&title, str_view(&result));
        }
        str_free(&result);
        result = title;
    }
    return result;
}

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static Str format_local_signature(const RAst *ast, const StrView *lines, size_t count, StrView name,
                                  const RAstNode *fn, StrList *params) {
    Str label = str_from(name);
    str_push(&label, '(');
    for (size_t i = 0; i < fn->args.len; ++i) {
        const RAstArg *formal = &fn->args.items[i];
        Str param = str_from(str_view(&formal->name));
        if (formal->value >= 0) {
            RLexRange range = node_at(ast, formal->value)->range;
            Str preview = r_lsp_ellipsize(r_lsp_first_line(lines, count, range), 24);
            str_append(&param, SV_LIT(" = "));
            str_append(&param, str_view(&preview));
            str_free(&preview);
        }
        if (i) str_append(&label, SV_LIT(", "));
        str_append(&label, str_view(&param));
        if (params) array_push(params, param);
        else str_free(&param);
    }
    str_push(&label, ')');
    return label;
}

Str r_lsp_local_signature_label(const RAst *ast, const StrView *lines, size_t count,
                                StrView name, const RAstNode *function) {
    return format_local_signature(ast, lines, count, name, function, NULL);
}

static void local_signature(RSignature *result, const StrView *lines, size_t count, StrView callee, int line, int col) {
    RAst ast = r_lsp_parse(lines, count);
    RScopeTable table = {0};
    RAnalysisDiagnostics diagnostics = {0};
    r_lsp_analyze(&ast, lines, count, (StrView){0}, false, &table, &diagnostics);
    int index = r_lsp_lookup(&table, callee, r_lsp_scope_at(&table, line, col));
    if (index >= 0) {
        const RBinding *binding = &table.bindings.items[index];
        const RAstNode *fn = node_at(&ast, binding->value_node);
        if (fn->kind == R_AST_FUNCTION) {
            result->label = format_local_signature(&ast, lines, count, callee, fn, &result->params);
            result->documentation = r_lsp_roxygen_title(&ast, binding->range.line);
        }
    }
    r_lsp_analysis_diagnostics_free(&diagnostics);
    r_lsp_scope_table_free(&table);
    r_lsp_parse_free(&ast);
}

RSignature r_lsp_signature(const StrView *lines, size_t count, int line, int col) {
    RSignature result = {.active_param = -1};
    RCursorContext cursor = r_lsp_cursor_context(lines, count, line, col);
    StrView callee = str_view(&cursor.callee);
    if (callee.len) {
        const RLspFunctionEntry *entry = r_lsp_find_function(callee);
        StrView package = str_view(&cursor.callee_package);
        if (entry && (!package.len || sv_eq_cstr(package, entry->package))) {
            result.label = r_lsp_builtin_signature(entry);
            result.documentation = str_printf("%s\n\nPackage: %s", entry->doc, entry->package);
            result.params = r_lsp_split_params(sv_from_cstr(entry->params));
        } else {
            local_signature(&result, lines, count, callee, line, col);
        }
        size_t len = result.params.len;
        StrView last = len ? str_view(&result.params.items[len - 1]) : (StrView){0};
        result.active_param = r_lsp_active_param(len, last, cursor.arg_index);
    }
    r_lsp_cursor_context_free(&cursor);
    return result;
}

void r_lsp_signature_free(RSignature *signature) {
    str_free(&signature->label);
    str_free(&signature->documentation);
    strlist_free(&signature->params);
}
