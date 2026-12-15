#include "python_lsp_source.h"

static StrView slice(StrView line, size_t from, size_t to) {
    return to > from ? sv_sub(line, from, to - from) : (StrView){0};
}

static size_t clamp_column(int col, size_t length) {
    return (size_t)col < length ? (size_t)col : length;
}

Str python_lsp_node_text(PythonLspSource source, const PyNode *node) {
    Str out = STR_INIT;
    if (!node) return out;
    PyPos start = node->start, end = node->end;
    if (start.line < 0 || (size_t)start.line >= source.count) return out;
    if (end.line >= 0 && (size_t)end.line >= source.count) end.line = (int)source.count - 1;
    if (end.line < start.line) return out;
    if (start.line == end.line) {
        StrView line = source.lines[start.line];
        return str_from(slice(line, clamp_column(start.col, line.len), clamp_column(end.col, line.len)));
    }

    for (int row = start.line; row <= end.line; ++row) {
        StrView line = source.lines[row];
        size_t from = row == start.line ? clamp_column(start.col, line.len) : 0;
        size_t to = row == end.line ? clamp_column(end.col, line.len) : line.len;
        StrView piece = slice(line, from, to);
        while (piece.len && (piece.ptr[0] == ' ' || piece.ptr[0] == '\t')) piece = sv_tail(piece, 1);
        if (piece.len && out.len) {
            char previous = out.ptr[out.len - 1];
            if (previous != ' ' && previous != '(' && previous != '[') str_push(&out, ' ');
        }
        for (size_t i = 0; i < piece.len; ++i) {
            char c = piece.ptr[i];
            if (c == ' ' && out.len && out.ptr[out.len - 1] == ' ') continue;
            str_push(&out, c);
        }
    }
    size_t length = out.len;
    while (length && out.ptr[length - 1] == ' ') --length;
    str_truncate(&out, length);
    return out;
}

static void append_node_text(Str *out, PythonLspSource source, const PyNode *node) {
    Str text = python_lsp_node_text(source, node);
    str_append(out, str_view(&text));
    str_free(&text);
}

Str python_lsp_parameter_text(PythonLspSource source, const PyNode *param) {
    if (sv_eq_cstr(str_view(&param->str_value), "/")) return str_from_cstr("/");
    Str out = str_from(str_view(&param->str_value));
    str_append(&out, str_view(&param->name));
    if (param->kids.len && param->kids.items[0]->kind != PY_NODE_PLACEHOLDER) {
        str_append(&out, SV_LIT(": "));
        append_node_text(&out, source, param->kids.items[0]);
    }
    if (param->kids.len > 1) {
        str_push(&out, '=');
        append_node_text(&out, source, param->kids.items[1]);
    }
    return out;
}

Str python_lsp_function_signature(PythonLspSource source, const PyNode *function) {
    Str out = str_from_cstr("(");
    for (size_t i = 0; i < function->params.len; ++i) {
        if (i) str_append(&out, SV_LIT(", "));
        Str param = python_lsp_parameter_text(source, function->params.items[i]);
        str_append(&out, str_view(&param));
        str_free(&param);
    }
    str_push(&out, ')');
    if (function->kind == PY_NODE_FUNCTION_DEF && function->kids.len) {
        str_append(&out, SV_LIT(" -> "));
        append_node_text(&out, source, function->kids.items[0]);
    }
    return out;
}

Str python_lsp_decorator_text(PythonLspSource source, const PyNode *node) {
    Str text = python_lsp_node_text(source, node);
    size_t begin = text.len && text.ptr[0] == '@' ? 1 : 0;
    while (begin < text.len && (text.ptr[begin] == ' ' || text.ptr[begin] == '\t')) ++begin;
    str_erase(&text, 0, begin);
    return text;
}

StrView python_lsp_docstring(const PyNode *node) {
    if (!node->body.len) return (StrView){0};
    const PyNode *first = node->body.items[0];
    if (first->kind != PY_NODE_EXPR_STMT || !first->kids.len) return (StrView){0};
    const PyNode *expr = first->kids.items[0];
    if (expr->kind != PY_NODE_STR && expr->kind != PY_NODE_F_STRING) return (StrView){0};
    return str_view(&expr->str_value);
}
