#include "cpp_ast_text.h"

#include "cpp_ast_lex.h"

Str cpp_ast_qualified_name(StrView prefix, StrView name) {
    if (!prefix.len) return str_from(name);
    Str qualified = str_from(prefix);
    str_append_cstr(&qualified, "::");
    str_append(&qualified, name);
    return qualified;
}

static void append_type(Str *out, CppAstTypeView type) {
    if (type.spelling.len) {
        str_append(out, type.spelling);
        return;
    }
    str_append(out, type.base);
    for (int i = 0; i < type.ptr_depth; i++) str_append_cstr(out, " *");
    if (type.is_ref) str_append_cstr(out, " &");
}

Str cpp_ast_type_text(CppAstTypeView type) {
    Str out = {0};
    append_type(&out, type);
    return out;
}

Str cpp_ast_signature_text(StrView name, const CppAstParamView *params, size_t count, StrView qualifiers) {
    Str out = str_from(name);
    str_push(&out, '(');
    for (size_t i = 0; i < count; i++) {
        if (i) str_append_cstr(&out, ", ");
        const CppAstParamView *param = &params[i];
        if (param->ellipsis) {
            str_append_cstr(&out, "...");
            continue;
        }
        const size_t start = out.len;
        append_type(&out, param->type);
        if (param->name.len) {
            if (out.len > start && out.ptr[out.len - 1] != '*' && out.ptr[out.len - 1] != '&') str_push(&out, ' ');
            str_append(&out, param->name);
        }
        if (param->has_default) str_append_cstr(&out, " = ...");
    }
    str_push(&out, ')');
    if (qualifiers.len) {
        str_push(&out, ' ');
        str_append(&out, qualifiers);
    }
    return out;
}

static bool type_qualifier(StrView word) {
    const char *const qualifiers[] = {"const", "volatile", "static", "inline", "constexpr", "mutable",
                                      "struct", "class", "enum", "typename", "unsigned", "signed"};
    for (size_t i = 0; i < sizeof qualifiers / sizeof qualifiers[0]; i++) {
        if (sv_eq_cstr(word, qualifiers[i])) return true;
    }
    return false;
}

StrView cpp_ast_type_base(StrView base, StrView spelling) {
    if (base.len) return base;
    size_t start = 0;
    for (size_t i = 0; i <= spelling.len; i++) {
        const char c = i < spelling.len ? spelling.ptr[i] : ' ';
        if (cpp_lex_ident_char((unsigned char)c) || c == ':') continue;
        if (i > start) {
            const StrView word = sv_sub(spelling, start, i - start);
            if (!type_qualifier(word)) base = word;
        }
        if (c == '<') break;
        start = i + 1;
    }
    return base;
}

bool cpp_ast_fundamental_spelling(StrView text) {
    bool any = false;
    size_t start = 0;
    for (size_t i = 0; i <= text.len; i++) {
        if (i < text.len && cpp_lex_ident_char((unsigned char)text.ptr[i])) continue;
        if (i > start) {
            const StrView word = sv_sub(text, start, i - start);
            if (!cpp_lex_fundamental_type(word) && !sv_eq_cstr(word, "const") && !sv_eq_cstr(word, "volatile")) {
                return false;
            }
            any = true;
        }
        start = i + 1;
    }
    return any;
}

Str cpp_ast_spell_source(const void *lines, size_t count, CppAstReadLine read, CppPos from, CppPos to) {
    Str result = {0};
    bool space = false;
    for (int line = from.line; line >= 0 && line <= to.line && (size_t)line < count; line++) {
        const StrView text = read(lines, (size_t)line);
        const size_t start = line == from.line && from.col > 0 ? (size_t)from.col : 0;
        size_t end = text.len;
        if (line == to.line) {
            const size_t col = to.col > 0 ? (size_t)to.col : 0;
            if (col < end) end = col;
        }
        for (size_t i = start; i < end; i++) {
            const char c = text.ptr[i];
            if (c == ' ' || c == '\t' || c == '\r') {
                space = true;
            } else {
                if (space && result.len) str_push(&result, ' ');
                str_push(&result, c);
                space = false;
            }
        }
        if (start < end) space = true;
    }
    return result;
}

Str cpp_ast_return_type_text(CppAstTypeView type, StrView declarator_suffix) {
    Str text = cpp_ast_type_text(type);
    if (type.spelling.len) str_append(&text, declarator_suffix);
    const StrView qualifiers[] = {SV_LIT("inline "), SV_LIT("__inline ")};
    for (size_t i = 0; i < sizeof qualifiers / sizeof qualifiers[0]; i++) {
        const size_t at = sv_find(str_view(&text), qualifiers[i], 0);
        if (at != SV_NPOS && (!at || text.ptr[at - 1] == ' ')) str_erase(&text, at, qualifiers[i].len);
    }
    return text;
}

Str cpp_ast_parameter_list_text(const void *params, size_t count, CppAstReadParameter read,
                                 const void *lines, size_t line_count, CppAstReadLine read_line) {
    Str out = str_from(SV_LIT("("));
    for (size_t i = 0; i < count; i++) {
        const CppAstParameterSpelling param = read(params, i);
        if (!param.present) continue;
        if (i) str_append_cstr(&out, ", ");
        if (param.ellipsis) {
            str_append_cstr(&out, "...");
            continue;
        }
        const size_t start = out.len;
        append_type(&out, param.type);
        const bool pack_in_type = sv_ends_with(sv_tail(str_view(&out), start), SV_LIT("..."));
        if (param.name.len) {
            if (out.len > start && out.ptr[out.len - 1] != ' ') str_push(&out, ' ');
            str_append(&out, param.name);
        }
        if (param.variadic && !pack_in_type) str_append_cstr(&out, "...");
        if (param.has_default) {
            Str value = {0};
            if (read_line && param.has_initializer) {
                value = cpp_ast_spell_source(lines, line_count, read_line, param.initializer_start, param.initializer_end);
            }
            str_append_cstr(&out, " = ");
            str_append(&out, value.len && value.len <= 48 ? str_view(&value) : SV_LIT("..."));
            str_free(&value);
        }
    }
    str_push(&out, ')');
    return out;
}

static bool increment_or_decrement(StrView name) {
    return sv_eq_cstr(name, "++") || sv_eq_cstr(name, "--");
}

static bool render_expression(Str *out, const void *node, CppAstExprAccess access) {
    if (!node) return false;
    const CppAstExprView expr = access.read(node);
    switch (expr.kind) {
        case CPP_NODE_Id: {
            const StrView text = expr.value.len ? expr.value : expr.name;
            str_append(out, text);
            return text.len != 0;
        }
        case CPP_NODE_This:
            str_append_cstr(out, "this");
            return true;
        case CPP_NODE_Literal:
            str_append(out, expr.name);
            return expr.name.len != 0;
        case CPP_NODE_Paren:
            return expr.child_count && render_expression(out, access.child(node, 0), access);
        case CPP_NODE_Member:
            if (!expr.child_count || !render_expression(out, access.child(node, 0), access)) return false;
            str_append(out, expr.value);
            str_append(out, expr.name);
            return true;
        case CPP_NODE_Subscript:
        case CPP_NODE_Binary:
            if (expr.child_count < 2 || !render_expression(out, access.child(node, 0), access)) return false;
            if (expr.kind == CPP_NODE_Subscript) {
                str_push(out, '[');
            } else {
                str_push(out, ' ');
                str_append(out, expr.name);
                str_push(out, ' ');
            }
            if (!render_expression(out, access.child(node, 1), access)) return false;
            if (expr.kind == CPP_NODE_Subscript) str_push(out, ']');
            return true;
        case CPP_NODE_Unary: {
            if (!expr.child_count || increment_or_decrement(expr.name)) return false;
            const bool postfix = sv_eq_cstr(expr.value, "postfix");
            if (!postfix) str_append(out, expr.name);
            if (!render_expression(out, access.child(node, 0), access)) return false;
            if (postfix) str_append(out, expr.name);
            return true;
        }
        default:
            return false;
    }
}

Str cpp_ast_render_expression(const void *node, CppAstExprAccess access) {
    Str out = {0};
    if (!render_expression(&out, node, access)) str_free(&out);
    return out;
}

bool cpp_ast_has_side_effect(const void *node, CppAstExprAccess access) {
    if (!node) return false;
    const CppAstExprView expr = access.read(node);
    switch (expr.kind) {
        case CPP_NODE_Call:
        case CPP_NODE_New:
        case CPP_NODE_Delete:
        case CPP_NODE_Throw:
        case CPP_NODE_Lambda:
            return true;
        case CPP_NODE_Unary:
            if (increment_or_decrement(expr.name)) return true;
            break;
        case CPP_NODE_Binary:
            if (sv_ends_with(expr.name, SV_LIT("=")) && !sv_eq_cstr(expr.name, "==") &&
                !sv_eq_cstr(expr.name, "!=") && !sv_eq_cstr(expr.name, "<=") && !sv_eq_cstr(expr.name, ">=")) {
                return true;
            }
            break;
        default:
            break;
    }
    for (size_t i = 0; i < expr.child_count; i++) {
        if (cpp_ast_has_side_effect(access.child(node, i), access)) return true;
    }
    return false;
}
