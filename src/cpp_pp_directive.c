#include "cpp_pp_directive.h"

static void read_header(CppPpDirective *directive, const CppPpExpandToken *body, size_t count) {
    const StrView first = body[0].lex.text;
    if (body[0].lex.kind == CPP_LEX_STRING && first.len >= 2 && first.ptr[0] == '"') {
        str_append_n(&directive->header, first.ptr + 1, first.len - 2);
    } else if (sv_eq_cstr(first, "<")) {
        directive->angled = true;
        for (size_t i = 1; i < count && !sv_eq_cstr(body[i].lex.text, ">"); i++) {
            if (i > 1 && body[i].lex.space_before) str_append_cstr(&directive->header, " ");
            str_append(&directive->header, body[i].lex.text);
        }
    }
}

static size_t read_definition(CppPpDirective *directive, const CppPpExpandToken *body, size_t count) {
    directive->name = body[0].lex.text;
    if (count < 2 || body[1].lex.kind != CPP_LEX_OP || !sv_eq_cstr(body[1].lex.text, "(") ||
        body[1].lex.space_before) return 1;

    directive->function_like = true;
    size_t i = 2;
    for (; i < count && !sv_eq_cstr(body[i].lex.text, ")"); i++) {
        const CppLexToken *param = &body[i].lex;
        if (sv_eq_cstr(param->text, "...")) {
            directive->variadic = true;
            array_push(&directive->params, sv_from_cstr("__VA_ARGS__"));
        } else if (param->kind == CPP_LEX_IDENT) {
            array_push(&directive->params, param->text);
            if (i + 1 < count && sv_eq_cstr(body[i + 1].lex.text, "...")) {
                directive->variadic = true;
                i++;
            }
        }
    }
    return i < count ? i + 1 : i;
}

void cpp_pp_read_directive(CppPpDirective *out, const CppPpExpandToken *tokens, size_t count, size_t start) {
    const CppLexToken *hash = &tokens[start].lex;
    size_t next = start + 1;
    while (next < count && tokens[next].lex.kind != CPP_LEX_END &&
           tokens[next].lex.directive_line == hash->directive_line) next++;

    *out = (CppPpDirective){
        .kind = CPP_PP_UNKNOWN, .start = hash->start, .end = hash->end, .end_line = hash->start.line,
        .body_start = start + 1, .next = next, .end_directive_line = -1,
    };
    if (out->body_start == next) {
        out->kind = CPP_PP_NONE;
        return;
    }
    const CppLexToken *word = &tokens[out->body_start].lex;
    if (word->kind == CPP_LEX_IDENT || word->kind == CPP_LEX_KEYWORD) {
        out->name = word->text;
        out->kind = cpp_pp_directive_kind(word->text);
        out->body_start++;
    }
    if (out->body_start == next) return;

    out->end = tokens[next - 1].lex.end;
    out->end_line = out->end.line;
    const CppPpExpandToken *body = tokens + out->body_start;
    switch (out->kind) {
        case CPP_PP_INCLUDE:
            read_header(out, body, next - out->body_start);
            break;
        case CPP_PP_DEFINE:
            out->body_start += read_definition(out, body, next - out->body_start);
            break;
        case CPP_PP_UNDEF:
        case CPP_PP_IFDEF:
        case CPP_PP_IFNDEF:
        case CPP_PP_ELIFDEF:
        case CPP_PP_ELIFNDEF:
        case CPP_PP_PRAGMA:
            out->name = body[0].lex.text;
            break;
        default:
            break;
    }
}

void cpp_pp_directive_free(CppPpDirective *directive) {
    str_free(&directive->header);
    array_free(&directive->params);
}

bool cpp_pp_directive_condition(CppPpExpansion *expansion, const CppPpExpandToken *tokens, size_t count,
                                CppPpIsDefined is_defined, bool evaluate, bool *certain) {
    CppPpExpandTokens condition = {0}, expanded = {0};
    for (size_t i = 0; i < count; i++) {
        CppPpExpandToken token = tokens[i];
        if (sv_eq_cstr(token.lex.text, "defined")) {
            size_t operand = i + 1;
            const bool parens = operand < count && sv_eq_cstr(tokens[operand].lex.text, "(");
            if (parens) operand++;
            const StrView name = operand < count ? tokens[operand].lex.text : (StrView){0};
            const bool defined = is_defined(expansion->context, name);
            token.lex.kind = CPP_LEX_NUMBER;
            token.lex.text = sv_from_cstr(defined ? "1" : "0");
            if (!defined) *certain = false;
            if (parens) {
                while (operand < count && !sv_eq_cstr(tokens[operand].lex.text, ")")) operand++;
            }
            i = operand;
        }
        array_push(&condition, token);
    }

    cpp_pp_expand_all(expansion, &condition, &expanded);
    bool value = false;
    if (evaluate) {
        ARRAY(CppPpToken) expression = {0};
        array_reserve(&expression, expanded.len);
        for (size_t i = 0; i < expanded.len; i++) {
            const CppLexToken *token = &expanded.items[i].lex;
            array_push(&expression, ((CppPpToken){token->kind, token->text}));
        }
        value = cpp_pp_condition(expression.items, expression.len, certain) != 0;
        array_free(&expression);
    }
    array_free(&condition);
    array_free(&expanded);
    cpp_pp_expansion_clear(expansion);
    return value;
}

bool cpp_pp_groups_active(const CppPpGroups *groups) {
    for (size_t i = 0; i < groups->len; i++) {
        if (!groups->items[i].active) return false;
    }
    return true;
}

bool cpp_pp_groups_certain(const CppPpGroups *groups) {
    for (size_t i = 0; i < groups->len; i++) {
        if (!groups->items[i].certain) return false;
    }
    return true;
}

CppPpGroup *cpp_pp_group_open(CppPpGroups *groups, size_t if_index, int line, bool value, bool certain) {
    CppPpGroup group = {
        .parent_active = cpp_pp_groups_active(groups), .if_index = if_index,
    };
    cpp_pp_group_advance(&group, line, value, cpp_pp_groups_certain(groups) && certain);
    array_push(groups, group);
    return &groups->items[groups->len - 1];
}

void cpp_pp_group_advance(CppPpGroup *group, int line, bool value, bool certain) {
    group->active = group->parent_active && value;
    group->taken = group->taken || group->active;
    group->group_line = line;
    group->certain = certain;
}
