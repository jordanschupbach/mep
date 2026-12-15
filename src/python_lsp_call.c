#include "python_lsp_call.h"

static bool op(const PythonToken *token, const char *text) {
    return token->kind == PY_TOKEN_OP && sv_eq_cstr(str_view(&token->text), text);
}

static bool closer(const PythonToken *token) {
    return op(token, ")") || op(token, "]") || op(token, "}");
}

static size_t open_call(const PythonToken *tokens, size_t cursor) {
    int depth = 0;
    for (size_t i = cursor; i-- > 0;) {
        const PythonToken *token = &tokens[i];
        if (token->kind == PY_TOKEN_NEWLINE || token->kind == PY_TOKEN_INDENT || token->kind == PY_TOKEN_DEDENT) {
            if (depth == 0) return SV_NPOS;
            continue;
        }
        if (closer(token)) {
            ++depth;
        } else if (op(token, "[") || op(token, "{")) {
            // Inside a display or subscript, keep looking for the enclosing call.
            if (depth > 0) --depth;
        } else if (op(token, "(")) {
            if (depth > 0) {
                --depth;
            } else {
                if (i == 0) return SV_NPOS;
                const PythonToken *before = &tokens[i - 1];
                return before->kind == PY_TOKEN_NAME || op(before, ")") || op(before, "]") ? i : SV_NPOS;
            }
        }
    }
    return SV_NPOS;
}

static Str callee_text(const PythonToken *tokens, size_t open) {
    size_t begin = open;
    bool want_name = true;
    while (begin > 0) {
        const PythonToken *token = &tokens[begin - 1];
        if (want_name ? token->kind != PY_TOKEN_NAME : !op(token, ".")) break;
        want_name = !want_name;
        --begin;
    }
    Str callee = STR_INIT;
    for (size_t i = begin; i < open; ++i) str_append(&callee, str_view(&tokens[i].text));
    return callee;
}

PythonCallSite python_lsp_call_site(const PythonToken *tokens, size_t count, PythonPosition pos) {
    size_t cursor = 0;
    while (cursor < count) {
        PythonPosition start = tokens[cursor].start;
        if (start.line > pos.line || (start.line == pos.line && start.col >= pos.col)) break;
        ++cursor;
    }
    PythonCallSite site = {0};
    size_t open = open_call(tokens, cursor);
    if (open == SV_NPOS) return site;
    site.callee = callee_text(tokens, open);
    int depth = 0;
    for (size_t i = open + 1; i < cursor; ++i) {
        const PythonToken *token = &tokens[i];
        if (op(token, "(") || op(token, "[") || op(token, "{")) ++depth;
        if (closer(token)) --depth;
        if (depth) continue;
        if (op(token, ",")) {
            ++site.active_param;
            site.keyword = (StrView){0};
        }
        if (op(token, "=") && i > open + 1 && tokens[i - 1].kind == PY_TOKEN_NAME) {
            site.keyword = str_view(&tokens[i - 1].text);
        }
    }
    return site;
}
