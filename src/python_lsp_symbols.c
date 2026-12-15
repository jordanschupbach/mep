#include "python_lsp_symbols.h"

#include <ctype.h>

static bool looks_constant(StrView name) {
    bool uppercase = false;
    for (size_t i = 0; i < name.len; ++i) {
        unsigned char c = (unsigned char)name.ptr[i];
        if (islower(c)) return false;
        if (isupper(c)) uppercase = true;
    }
    return uppercase;
}

static Str definition_detail(PythonLspSource source, const PyNode *node) {
    if (node->kind == PY_NODE_FUNCTION_DEF) {
        Str signature = python_lsp_function_signature(source, node);
        if (node->is_async) str_insert(&signature, 0, SV_LIT("async "));
        return signature;
    }
    Str bases = STR_INIT;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *base = node->kids.items[i];
        if (base->kind == PY_NODE_KEYWORD) continue;
        if (bases.len) str_append(&bases, SV_LIT(", "));
        Str text = python_lsp_node_text(source, base);
        str_append(&bases, str_view(&text));
        str_free(&text);
    }
    if (bases.len) {
        str_insert(&bases, 0, SV_LIT("("));
        str_push(&bases, ')');
    }
    return bases;
}

enum {
    SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_FIELD = 8,
    SYMBOL_FUNCTION = 12, SYMBOL_VARIABLE = 13, SYMBOL_CONSTANT = 14,
};

static PythonSymbol symbol(const PyNode *stmt, StrView name, PyPos selection, int parent, int kind) {
    return (PythonSymbol){
        .name = name, .kind = kind, .line_start = stmt->start.line, .line_end = stmt->end.line,
        .sel_line = selection.line, .sel_col_start = selection.col,
        .sel_col_end = selection.col + (int)name.len, .parent = parent,
    };
}

static void suite(PythonLspSource source, const PyNodeArray *body, int parent, bool in_class,
                  bool allow_bindings, PythonSymbols *out) {
    for (size_t i = 0; i < body->len; ++i) {
        const PyNode *stmt = body->items[i];
        if (stmt->kind == PY_NODE_FUNCTION_DEF || stmt->kind == PY_NODE_CLASS_DEF) {
            bool is_class = stmt->kind == PY_NODE_CLASS_DEF;
            int kind = is_class ? SYMBOL_CLASS : in_class ? SYMBOL_METHOD : SYMBOL_FUNCTION;
            PythonSymbol item = symbol(stmt, str_view(&stmt->name), stmt->name_pos, parent, kind);
            item.detail = definition_detail(source, stmt);
            int index = (int)out->len;
            array_push(out, item);
            suite(source, &stmt->body, index, is_class, is_class, out);
        } else if ((stmt->kind == PY_NODE_ASSIGN || stmt->kind == PY_NODE_ANN_ASSIGN) && allow_bindings) {
            for (size_t j = 0; j < stmt->targets.len; ++j) {
                const PyNode *target = stmt->targets.items[j];
                if (target->kind != PY_NODE_NAME) continue;
                StrView name = str_view(&target->name);
                int kind = in_class ? SYMBOL_FIELD : looks_constant(name) ? SYMBOL_CONSTANT : SYMBOL_VARIABLE;
                PythonSymbol item = symbol(stmt, name, target->start, parent, kind);
                if (stmt->kind == PY_NODE_ANN_ASSIGN && stmt->kids.len) {
                    item.detail = python_lsp_node_text(source, stmt->kids.items[0]);
                }
                array_push(out, item);
            }
        } else if (stmt->kind == PY_NODE_IF || stmt->kind == PY_NODE_TRY) {
            // Guarded definitions still belong to the enclosing scope.
            suite(source, &stmt->body, parent, in_class, allow_bindings, out);
            suite(source, &stmt->orelse, parent, in_class, allow_bindings, out);
            suite(source, &stmt->finalbody, parent, in_class, allow_bindings, out);
            for (size_t j = 0; j < stmt->handlers.len; ++j) {
                suite(source, &stmt->handlers.items[j]->body, parent, in_class, allow_bindings, out);
            }
        }
    }
}

PythonSymbols python_lsp_symbols(PythonLspSource source, const PyNode *module) {
    PythonSymbols symbols = {0};
    suite(source, &module->body, -1, false, true, &symbols);
    return symbols;
}

void python_lsp_symbols_free(PythonSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) str_free(&symbols->items[i].detail);
    array_free(symbols);
}
