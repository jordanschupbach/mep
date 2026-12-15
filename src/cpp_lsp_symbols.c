#include "cpp_lsp_symbols.h"
#include "cpp_lsp_text.h"

#include "base/mem.h"
#include "cpp_ast_text.h"
#include "cpp_frontend.h"

static const CppAstTreeNode *child_at(const CppParserNodes *nodes, size_t i) {
    return i < nodes->len ? (const void *)nodes->items[i] : NULL;
}

static StrView name_or(StrView name, StrView fallback) {
    return name.len ? name : fallback;
}

static CppAstTypeView type_view(const CppAstTreeNode *node) {
    if (!node) return (CppAstTypeView){0};
    return (CppAstTypeView){str_view(&node->type_text), str_view(&node->type_base),
                            node->fields.ptr_depth, node->fields.is_ref};
}

static Str signature_text(const CppAstTreeNode *fn) {
    CppAstParamView *params = xcalloc(fn->params.len, sizeof *params);
    for (size_t i = 0; i < fn->params.len; i++) {
        const CppAstTreeNode *param = child_at(&fn->params, i);
        if (!param) continue;
        params[i].name = str_view(&param->name);
        params[i].type = type_view(child_at(&param->kids, 0));
        params[i].has_default = param->kids.len > 1;
        params[i].ellipsis = param->fields.is_variadic && !param->name.len && !param->kids.len;
    }
    Str detail = cpp_ast_signature_text(str_view(&fn->name), params, fn->params.len,
                                        str_view(&fn->trailing_qualifiers));
    free(params);
    return detail;
}

static int add(CppOutlineSymbols *out, const CppAstTreeNode *node, StrView name,
               int kind, Str detail, int parent) {
    const CppNodeFields *f = &node->fields;
    const int index = (int)out->len;
    const CppOutlineSymbol symbol = {
        .name = str_from(name), .detail = detail, .kind = kind,
        .line_start = f->start.line, .line_end = f->end.line,
        .sel_line = f->name_pos.line, .sel_col_start = f->name_pos.col,
        .sel_col_end = f->name_end.col > f->name_pos.col ? f->name_end.col : f->name_pos.col + (int)name.len,
        .parent = parent,
    };
    array_push(out, symbol);
    return index;
}

static void walk(CppOutlineSymbols *out, const CppAstTreeNode *decl, int parent);

static void walk_children(CppOutlineSymbols *out, const CppParserNodes *nodes, int parent) {
    for (size_t i = 0; i < nodes->len; i++) walk(out, child_at(nodes, i), parent);
}

static void walk(CppOutlineSymbols *out, const CppAstTreeNode *decl, int parent) {
    if (!decl) return;
    const StrView name = str_view(&decl->name);
    const StrView value = str_view(&decl->value);
    switch (decl->fields.kind) {
        case CPP_NODE_Namespace:
            parent = add(out, decl, name_or(name, SV_LIT("(anonymous namespace)")),
                         3, str_from(SV_LIT("namespace")), parent);
            walk_children(out, &decl->body, parent);
            break;
        case CPP_NODE_LinkageSpec:
            walk_children(out, &decl->body, parent);
            break;
        case CPP_NODE_Class: {
            if (!decl->fields.is_definition && !name.len) break;
            Str detail = str_from(value);
            for (size_t i = 0; i < decl->bases.len; i++) {
                const CppAstTreeNode *base = child_at(&decl->bases, i);
                str_append_cstr(&detail, i ? ", " : " : ");
                str_append(&detail, str_view(&base->name));
            }
            parent = add(out, decl, name_or(name, SV_LIT("(anonymous)")),
                         sv_eq_cstr(value, "class") ? 5 : 23, detail, parent);
            walk_children(out, &decl->body, parent);
            break;
        }
        case CPP_NODE_Enum:
            parent = add(out, decl, name_or(name, SV_LIT("(anonymous enum)")), 10, str_from(value), parent);
            for (size_t i = 0; i < decl->body.len; i++) {
                const CppAstTreeNode *entry = child_at(&decl->body, i);
                if (entry) add(out, entry, str_view(&entry->name), 22, (Str){0}, parent);
            }
            break;
        case CPP_NODE_Function: {
            Str detail = signature_text(decl);
            Str return_type = cpp_ast_type_text(type_view(child_at(&decl->kids, 0)));
            if (return_type.len) {
                str_append_cstr(&detail, " -> ");
                str_append(&detail, str_view(&return_type));
            }
            str_free(&return_type);
            const StrView qualified = str_view(&decl->qualified);
            const bool member = parent >= 0 || sv_find(qualified, SV_LIT("::"), 0) != SV_NPOS;
            add(out, decl, name_or(qualified, name), member ? 6 : 12, detail, parent);
            break;
        }
        case CPP_NODE_Variable:
        case CPP_NODE_Field: {
            if (!name.len) break;
            const CppAstTreeNode *type = child_at(&decl->kids, 0);
            const bool constant = decl->fields.is_constexpr || (type && type->fields.is_const);
            const int kind = decl->fields.kind == CPP_NODE_Field ? 8 : (constant ? 14 : 13);
            add(out, decl, name, kind, cpp_ast_type_text(type_view(type)), parent);
            break;
        }
        case CPP_NODE_Typedef:
        case CPP_NODE_UsingAlias:
            if (name.len) {
                add(out, decl, name, 5, cpp_ast_type_text(type_view(child_at(&decl->kids, 0))), parent);
            }
            break;
        case CPP_NODE_Concept:
            add(out, decl, name, 11, str_from(SV_LIT("concept")), parent);
            break;
        case CPP_NODE_DeclStmt:
        case CPP_NODE_Friend:
            walk_children(out, &decl->kids, parent);
            break;
        default:
            break;
    }
}

typedef struct OutlineOrder {
    int parent, line;
    size_t index;
} OutlineOrder;

static int compare_order(const void *left, const void *right) {
    const OutlineOrder *a = left, *b = right;
    if (a->parent != b->parent) return a->parent < b->parent ? -1 : 1;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->index > b->index) - (a->index < b->index);
}

static void append_siblings(CppOutlineSymbols *out, const CppOutlineSymbols *source,
                            const OutlineOrder *order, const size_t *first, int old_parent, int new_parent) {
    for (size_t i = first[(size_t)(old_parent + 1)]; i < source->len && order[i].parent == old_parent; i++) {
        const size_t old_index = order[i].index;
        const int new_index = (int)out->len;
        CppOutlineSymbol symbol = source->items[old_index];
        symbol.parent = new_parent;
        array_push(out, symbol);
        append_siblings(out, source, order, first, (int)old_index, new_index);
    }
}

static void order_outline(CppOutlineSymbols *symbols) {
    const size_t count = symbols->len;
    if (count < 2) return;
    OutlineOrder *order = xmalloc(xmul(count, sizeof *order));
    for (size_t i = 0; i < count; i++) {
        order[i] = (OutlineOrder){symbols->items[i].parent, symbols->items[i].line_start, i};
    }
    qsort(order, count, sizeof *order, compare_order);

    size_t *first = xmalloc(xmul(count + 1, sizeof *first));
    for (size_t i = 0; i <= count; i++) first[i] = count;
    for (size_t i = 0; i < count; i++) {
        if (i == 0 || order[i - 1].parent != order[i].parent) first[(size_t)(order[i].parent + 1)] = i;
    }

    // Rebuild the preorder so each child points to its parent's new index.
    CppOutlineSymbols ordered = {0};
    array_reserve(&ordered, count);
    append_siblings(&ordered, symbols, order, first, -1, -1);
    array_free(symbols);
    *symbols = ordered;
    free(first);
    free(order);
}

void cpp_lsp_collect_symbols(const StrView *lines, size_t count, CppOutlineSymbols *out) {
    CppFrontendResult front;
    cpp_frontend_parse(&front, lines, count, NULL);
    const StrMap *macros = &front.preprocessed.macros.entries;
    *out = (CppOutlineSymbols){0};
    for (size_t i = 0; i < strmap_len(macros); i++) {
        const CppPpMacro *macro = strmap_value_at(macros, i);
        if (macro->predefined) continue;
        const StrView name = strmap_key_at(macros, i);
        const int line = macro->line;
        const int column = line >= 0 && (size_t)line < count ? cpp_lsp_macro_name_column(lines[line], name) : 0;
        const CppOutlineSymbol symbol = {
            .name = str_from(name),
            .detail = str_from(macro->view.function_like ? SV_LIT("function-like macro") : SV_LIT("macro")),
            .kind = 14, .line_start = line, .line_end = line, .sel_line = line,
            .sel_col_start = column, .sel_col_end = column + (int)name.len, .parent = -1,
        };
        array_push(out, symbol);
    }
    if (front.parsed.unit) walk_children(out, &front.parsed.unit->body, -1);
    cpp_frontend_free(&front);
    order_outline(out);
}

void cpp_lsp_outline_free(CppOutlineSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; i++) {
        str_free(&symbols->items[i].name);
        str_free(&symbols->items[i].detail);
    }
    array_free(symbols);
}
