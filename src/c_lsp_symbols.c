#include "c_lsp_symbols.h"
#include "c_lsp_macros.h"

#include "base/sort.h"
#include "c_ast_parse_unit.h"

enum {
    SYMBOL_MODULE = 2, SYMBOL_FIELD = 8, SYMBOL_ENUM = 10, SYMBOL_FUNCTION = 12,
    SYMBOL_VARIABLE = 13, SYMBOL_CONSTANT = 14, SYMBOL_ENUM_MEMBER = 22,
    SYMBOL_STRUCT = 23, SYMBOL_TYPE_PARAMETER = 26,
};

Str c_lsp_describe_parameter(const CNode *param) {
    if (sv_eq_cstr(str_view(&param->name), "...")) return str_from_cstr("...");
    Str out = str_from(param->type.spelling.len ? str_view(&param->type.spelling) : SV_LIT("int"));
    if (param->name.len) {
        if (out.len && out.ptr[out.len - 1] != '*') str_push(&out, ' ');
        str_append(&out, str_view(&param->name));
    }
    return out;
}

Str c_lsp_describe_declaration(const CNode *node) {
    Str out = {0};
    if (node->flags & C_AST_FLAG_Typedef) str_append_cstr(&out, "typedef ");
    else if (node->flags & C_AST_FLAG_Static) str_append_cstr(&out, "static ");
    else if (node->flags & C_AST_FLAG_Extern) str_append_cstr(&out, "extern ");
    str_append(&out, node->type.spelling.len ? str_view(&node->type.spelling) : SV_LIT("int"));
    if (out.len && out.ptr[out.len - 1] != '*' && out.ptr[out.len - 1] != ' ') str_push(&out, ' ');
    str_append(&out, str_view(&node->name));
    if (node->type.fields.is_function || node->params.len) {
        str_push(&out, '(');
        for (size_t i = 0; i < node->params.len; ++i) {
            if (i) str_append_cstr(&out, ", ");
            Str param = c_lsp_describe_parameter(node->params.items[i]);
            str_append(&out, str_view(&param));
            str_free(&param);
        }
        if (!node->params.len) str_append_cstr(&out, "void");
        str_push(&out, ')');
    }
    for (int i = 0; i < node->type.fields.array_dims; ++i) str_append_cstr(&out, "[]");
    return out;
}

static void add_symbol(CLspOutline *out, const CNode *node, StrView name, Str detail, int kind) {
    CLspOutlineSymbol symbol = {
        .name = str_from(name), .detail = detail, .kind = kind, .line_start = node->start.line,
        .line_end = node->end.line, .parent = -1, .sel_line = node->name_pos.line,
        .sel_col_start = node->name_pos.col, .sel_col_end = node->name_end_col > node->name_pos.col
            ? node->name_end_col : node->name_pos.col + (int)name.len,
    };
    array_push(out, symbol);
}

static bool is_tag(const CNode *node) {
    return node->kind == C_AST_NODE_RecordDecl || node->kind == C_AST_NODE_EnumDecl;
}

static void add_tag(CLspOutline *out, const CNode *tag, StrView typedef_name) {
    bool enumeration = tag->kind == C_AST_NODE_EnumDecl;
    StrView name = tag->name.len ? str_view(&tag->name) : typedef_name.len ? typedef_name : SV_LIT("(anonymous)");
    add_symbol(out, tag, name, str_from(enumeration ? SV_LIT("enum") : str_view(&tag->str_value)),
               enumeration ? SYMBOL_ENUM : SYMBOL_STRUCT);
    for (size_t i = 0; i < tag->body.len; ++i) {
        const CNode *member = tag->body.items[i];
        if (member->kind == C_AST_NODE_Enumerator && member->name.len)
            add_symbol(out, member, str_view(&member->name), str_from_cstr("enumeration constant"), SYMBOL_ENUM_MEMBER);
        else if (member->kind == C_AST_NODE_Field && member->name.len)
            add_symbol(out, member, str_view(&member->name), str_from(str_view(&member->type.spelling)), SYMBOL_FIELD);
        else if (is_tag(member))
            add_tag(out, member, (StrView){0});
    }
}

static void add_declaration(CLspOutline *out, const CNode *node) {
    bool is_typedef = (node->flags & C_AST_FLAG_Typedef) != 0;
    StrView typedef_name = {0};
    if (is_typedef) {
        for (size_t i = 0; i < node->kids.len; ++i) {
            const CNode *kid = node->kids.items[i];
            if (kid->kind == C_AST_NODE_Declarator && kid->name.len) {
                typedef_name = str_view(&kid->name);
                break;
            }
        }
    }
    bool anonymous_tag = false;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const CNode *kid = node->kids.items[i];
        if (!is_tag(kid)) continue;
        if (kid->body.len || kid->name.len) add_tag(out, kid, typedef_name);
        if (!kid->name.len && kid->body.len) anonymous_tag = true;
    }
    for (size_t i = 0; i < node->kids.len; ++i) {
        const CNode *kid = node->kids.items[i];
        if (kid->kind != C_AST_NODE_Declarator || !kid->name.len) continue;
        StrView name = str_view(&kid->name);
        int kind = SYMBOL_VARIABLE;
        if (is_typedef) {
            if (anonymous_tag && sv_eq(name, typedef_name)) continue;
            kind = SYMBOL_TYPE_PARAMETER;
        } else if (kid->type.fields.is_function) {
            kind = SYMBOL_FUNCTION;
        } else if (kid->type.fields.is_const || (node->flags & C_AST_FLAG_Const)) {
            kind = SYMBOL_CONSTANT;
        }
        add_symbol(out, kid, name, c_lsp_describe_declaration(kid), kind);
    }
}

static int compare_line(const void *left, const void *right, void *context) {
    (void)context;
    int a = ((const CLspOutlineSymbol *)left)->line_start;
    int b = ((const CLspOutlineSymbol *)right)->line_start;
    return (a > b) - (a < b);
}

CLspOutline c_lsp_outline(const StrView *lines, size_t count) {
    CAstFrontend frontend;
    c_ast_frontend_read(&frontend, lines, count);
    CNode *unit = c_ast_parse_unit(&frontend, NULL);
    CLspOutline out = ARRAY_INIT;
    for (size_t i = 0; i < frontend.directives.len; ++i) {
        const CAstFrontendDirective *record = &frontend.directives.items[i];
        const CAstDirective *directive = &record->parsed;
        if (directive->kind != C_AST_PP_DEFINE || !directive->name.len) continue;
        CLspOutlineSymbol symbol = {
            .name = str_from(directive->name), .detail = c_lsp_render_macro(directive->name, directive->function_like, &directive->params, directive->body),
            .kind = directive->function_like ? SYMBOL_MODULE : SYMBOL_CONSTANT,
            .line_start = record->span.start.line, .line_end = record->span.end.line, .parent = -1,
            .sel_line = record->span.start.line, .sel_col_start = directive->name_col,
            .sel_col_end = directive->name_end_col,
        };
        array_push(&out, symbol);
    }
    for (size_t i = 0; i < unit->body.len; ++i) {
        const CNode *node = unit->body.items[i];
        if (node->kind == C_AST_NODE_FunctionDef && node->name.len)
            add_symbol(&out, node, str_view(&node->name), c_lsp_describe_declaration(node), SYMBOL_FUNCTION);
        else if (node->kind == C_AST_NODE_Declaration)
            add_declaration(&out, node);
    }
    sort_stable(out.items, out.len, sizeof *out.items, compare_line, NULL);
    for (size_t i = 0; i < out.len; ++i) {
        CLspOutlineSymbol *symbol = &out.items[i];
        for (size_t j = i; j-- > 0;) {
            const CLspOutlineSymbol *parent = &out.items[j];
            if (parent->line_start <= symbol->line_start && symbol->line_end <= parent->line_end &&
                (parent->kind == SYMBOL_STRUCT || parent->kind == SYMBOL_ENUM)) {
                symbol->parent = (int)j;
                break;
            }
        }
    }
    c_ast_node_free(unit);
    c_ast_frontend_free(&frontend);
    return out;
}

void c_lsp_outline_free(CLspOutline *outline) {
    for (size_t i = 0; i < outline->len; ++i) {
        str_free(&outline->items[i].name);
        str_free(&outline->items[i].detail);
    }
    array_free(outline);
}
