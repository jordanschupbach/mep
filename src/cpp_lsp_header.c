#include "cpp_lsp_header.h"

#include "base/mem.h"
#include "cpp_ast_text.h"
#include "cpp_lsp_text.h"

typedef struct HeaderWalk {
    CppLspHeader *header;
    CppLspComments comments;
    const StrList *lines;
} HeaderWalk;

static const CppAstTreeNode *child(const CppParserNodes *nodes, size_t i) {
    return i < nodes->len ? (const void *)nodes->items[i] : NULL;
}

static CppAstTypeView type_view(const CppAstTreeNode *node) {
    if (!node) return (CppAstTypeView){0};
    return (CppAstTypeView){str_view(&node->type_text), str_view(&node->type_base),
                            node->fields.ptr_depth, node->fields.is_ref};
}

static CppAstParameterSpelling read_parameter(const void *context, size_t i) {
    const CppAstTreeNode *param = child(context, i);
    if (!param) return (CppAstParameterSpelling){0};
    const CppAstTreeNode *init = child(&param->kids, 1);
    return (CppAstParameterSpelling){
        .name = str_view(&param->name), .type = type_view(child(&param->kids, 0)),
        .initializer_start = init ? init->fields.start : (CppPos){0},
        .initializer_end = init ? init->fields.end : (CppPos){0}, .present = true,
        .variadic = param->fields.is_variadic,
        .ellipsis = param->fields.is_variadic && !param->name.len && !param->kids.len,
        .has_default = param->kids.len > 1, .has_initializer = init != NULL,
    };
}

static StrView read_line(const void *context, size_t i) {
    return str_view(&((const StrList *)context)->items[i]);
}

static void read_comment(const void *context, size_t i, CppLexComment *out) {
    *out = ((const CppLexComment *)context)[i];
}

static CppSymbolKind class_kind(StrView spelling) {
    if (sv_eq_cstr(spelling, "struct")) return CPP_SYMBOL_Struct;
    if (sv_eq_cstr(spelling, "union")) return CPP_SYMBOL_Union;
    return CPP_SYMBOL_Class;
}

static void append_function_detail(CppHeaderSymbol *symbol, const CppAstTreeNode *decl,
                                    CppAstTypeView type, const StrList *lines) {
    symbol->detail = cpp_ast_return_type_text(type, str_view(&decl->return_suffix));
    if (symbol->detail.len) str_push(&symbol->detail, ' ');
    str_append(&symbol->detail, str_view(&decl->name));
    Str params = cpp_ast_parameter_list_text(&decl->params, decl->params.len, read_parameter,
                                             lines, lines->len, read_line);
    str_append(&symbol->detail, str_view(&params));
    str_free(&params);
    if (decl->trailing_qualifiers.len) {
        str_push(&symbol->detail, ' ');
        str_append(&symbol->detail, str_view(&decl->trailing_qualifiers));
    }
}

static void collect(HeaderWalk *walk, StrView prefix, const CppAstTreeNode *node) {
    if (!node || walk->header->symbols.len > 4000) return;
    for (size_t i = 0; i < node->body.len; i++) {
        const CppAstTreeNode *decl = child(&node->body, i);
        if (!decl) continue;
        const StrView name = str_view(&decl->name);
        const StrView value = str_view(&decl->value);
        if (decl->fields.kind == CPP_NODE_Namespace && name.len) {
            Str qualified = cpp_ast_qualified_name(prefix, name);
            collect(walk, str_view(&qualified), decl);
            str_free(&qualified);
            continue;
        }
        if (decl->fields.kind == CPP_NODE_Namespace || decl->fields.kind == CPP_NODE_LinkageSpec) {
            collect(walk, prefix, decl);
            continue;
        }
        CppSymbolKind kind;
        switch (decl->fields.kind) {
            case CPP_NODE_NamespaceAlias: if (!value.len) continue; kind = CPP_SYMBOL_Namespace; break;
            case CPP_NODE_Class: kind = class_kind(value); break;
            case CPP_NODE_Enum: kind = CPP_SYMBOL_Enum; break;
            case CPP_NODE_Enumerator: kind = CPP_SYMBOL_Enumerator; break;
            case CPP_NODE_Function: kind = prefix.len ? CPP_SYMBOL_Method : CPP_SYMBOL_Function; break;
            case CPP_NODE_Variable: kind = CPP_SYMBOL_Variable; break;
            case CPP_NODE_Field: kind = CPP_SYMBOL_Field; break;
            case CPP_NODE_Typedef:
            case CPP_NODE_UsingAlias: kind = CPP_SYMBOL_Typedef; break;
            case CPP_NODE_Concept: kind = CPP_SYMBOL_Concept; break;
            default: continue;
        }
        if (!name.len && kind != CPP_SYMBOL_Enumerator && kind != CPP_SYMBOL_Concept) continue;
        CppHeaderSymbol symbol = {
            .name = str_from(name), .qualified = cpp_ast_qualified_name(prefix, name), .kind = kind,
            .pos = decl->fields.name_pos, .end_col = decl->fields.name_end.col,
            .doc = cpp_lsp_doc_above(walk->comments, decl->fields.start.line),
        };
        const CppAstTypeView type = type_view(child(&decl->kids, 0));
        const bool nested = decl->fields.kind == CPP_NODE_Class || decl->fields.kind == CPP_NODE_Enum;
        if (nested) {
            symbol.detail = str_from(value);
            str_push(&symbol.detail, ' ');
            str_append(&symbol.detail, str_view(&symbol.qualified));
            for (size_t j = 0; j < decl->bases.len; j++) {
                const CppAstTreeNode *base = child(&decl->bases, j);
                if (base && base->name.len) strlist_push(&symbol.bases, str_view(&base->name));
            }
        } else if (kind == CPP_SYMBOL_Namespace) {
            symbol.alias_target = str_from(value);
            symbol.detail = str_from(SV_LIT("namespace "));
            str_append(&symbol.detail, name);
            str_append_cstr(&symbol.detail, " = ");
            str_append(&symbol.detail, value);
        } else if (kind == CPP_SYMBOL_Function || kind == CPP_SYMBOL_Method) {
            symbol.type_base = str_from(cpp_ast_type_base(type.base, type.spelling));
            append_function_detail(&symbol, decl, type, walk->lines);
        } else if (kind == CPP_SYMBOL_Variable || kind == CPP_SYMBOL_Field || kind == CPP_SYMBOL_Typedef) {
            symbol.type_base = str_from(cpp_ast_type_base(type.base, type.spelling));
            Str rendered = cpp_ast_type_text(type);
            if (kind == CPP_SYMBOL_Typedef) {
                symbol.detail = str_from(SV_LIT("using "));
                str_append(&symbol.detail, name);
                str_append_cstr(&symbol.detail, " = ");
                str_append(&symbol.detail, str_view(&rendered));
                str_free(&rendered);
            } else {
                symbol.detail = rendered;
                str_push(&symbol.detail, ' ');
                str_append(&symbol.detail, str_view(&symbol.qualified));
            }
        }
        array_push(&walk->header->symbols, symbol);
        if (nested) collect(walk, str_view(&symbol.qualified), decl);
    }
}

CppLspHeader *cpp_lsp_parse_header(const StrList *lines, const CppFrontendOptions *options) {
    CppLspHeader *header = xcalloc(1, sizeof *header);
    StrView *views = xmalloc(xmul(lines->len, sizeof *views));
    for (size_t i = 0; i < lines->len; i++) views[i] = str_view(&lines->items[i]);
    CppFrontendResult front;
    cpp_frontend_parse(&front, views, lines->len, options);
    free(views);
    HeaderWalk walk = {header, {front.lex.comments.items, front.lex.comments.len, read_comment}, lines};
    collect(&walk, (StrView){0}, front.parsed.unit);
    const StrMap *macros = &front.preprocessed.macros.entries;
    size_t *order = strmap_sorted_order(macros);
    for (size_t i = 0; i < strmap_len(macros); i++) {
        const CppPpMacro *macro = strmap_value_at(macros, order[i]);
        if (macro->predefined) continue;
        const StrView name = strmap_key_at(macros, order[i]);
        CppHeaderSymbol symbol = {
            .name = str_from(name), .qualified = str_from(name), .kind = CPP_SYMBOL_Macro,
            .pos = {macro->line, 0}, .end_col = (int)name.len, .function_like_macro = macro->view.function_like,
            .detail = str_from(SV_LIT("#define ")),
        };
        str_append(&symbol.detail, name);
        array_push(&header->symbols, symbol);
    }
    free(order);
    for (size_t i = 0; i < front.includes.len; i++) {
        const StrView resolved = str_view(&front.includes.items[i].resolved);
        if (resolved.len) strlist_push(&header->includes, resolved);
    }
    cpp_frontend_free(&front);
    return header;
}

void cpp_lsp_free_header(CppLspHeader *header) {
    for (size_t i = 0; i < header->symbols.len; i++) {
        CppHeaderSymbol *symbol = &header->symbols.items[i];
        str_free(&symbol->name);
        str_free(&symbol->qualified);
        str_free(&symbol->detail);
        str_free(&symbol->doc);
        str_free(&symbol->type_base);
        str_free(&symbol->alias_target);
        strlist_free(&symbol->bases);
    }
    array_free(&header->symbols);
    strlist_free(&header->includes);
    free(header);
}
