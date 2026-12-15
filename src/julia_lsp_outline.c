#include "julia_lsp_outline.h"

// LSP SymbolKind values.
enum { SYMBOL_MODULE = 2, SYMBOL_CLASS = 5, SYMBOL_FIELD = 8, SYMBOL_FUNCTION = 12,
       SYMBOL_VARIABLE = 13, SYMBOL_CONSTANT = 14 };

typedef struct Outline {
    const JuliaLspSyntax *syntax;
    const JuliaLspSource *source;
    Arena *arena;
    ARRAY(JuliaWireSymbol) items;
} Outline;

static const JuliaLspNode *node_at(const Outline *outline, int id) { return &outline->syntax->nodes.items[id]; }

static int child_at(const Outline *outline, const JuliaLspNode *node, uint32_t index) {
    return (int)outline->syntax->kids.items[node->kid0 + index];
}

static StrView node_text(const JuliaLspSyntax *syntax, StrView text, int id) {
    const JuliaLspNode *node = &syntax->nodes.items[id];
    return sv_sub(text, node->b, node->e - node->b);
}

static Str dedent_docstring(StrView text) {
    size_t first = sv_find_char(text, '\n', 0);
    size_t indent = SIZE_MAX;
    if (first != SV_NPOS) {
        for (size_t start = first + 1; start < text.len;) {
            size_t end = sv_find_char(text, '\n', start);
            if (end == SV_NPOS) end = text.len;
            size_t pos = start;
            while (pos < end && (text.ptr[pos] == ' ' || text.ptr[pos] == '\t')) ++pos;
            if (pos < end && pos - start < indent) indent = pos - start;
            start = end + 1;
        }
    }

    Str result = STR_INIT;
    for (size_t start = 0; start < text.len;) {
        size_t end = sv_find_char(text, '\n', start);
        if (end == SV_NPOS) end = text.len;
        size_t skip = start && end - start >= indent ? indent : 0;
        str_append(&result, sv_sub(text, start + skip, end - start - skip));
        if (end < text.len) str_push(&result, '\n');
        start = end + 1;
    }
    size_t end = result.len;
    while (end && (result.ptr[end - 1] == '\n' || result.ptr[end - 1] == ' ')) --end;
    str_truncate(&result, end);
    size_t begin = 0;
    while (begin < end && result.ptr[begin] == '\n') ++begin;
    str_erase(&result, 0, begin);
    return result;
}

Str julia_lsp_docstring(const JuliaLspSyntax *syntax, StrView text, int definition) {
    for (int id = definition; id >= 0; id = syntax->nodes.items[id].parent) {
        const JuliaLspNode *node = &syntax->nodes.items[id];
        if (node->k == JULIA_LSP_NODE_Doc && node->nkid) {
            const JuliaLspNode *literal = &syntax->nodes.items[syntax->kids.items[node->kid0]];
            if (literal->k != JULIA_LSP_NODE_String) return (Str)STR_INIT;
            Str raw = STR_INIT;
            for (uint32_t i = 0; i < literal->nkid; ++i) {
                int child = (int)syntax->kids.items[literal->kid0 + i];
                bool interpolation = syntax->nodes.items[child].k != JULIA_LSP_NODE_StrLit;
                if (interpolation) str_append(&raw, SV_LIT("$("));
                str_append(&raw, node_text(syntax, text, child));
                if (interpolation) str_push(&raw, ')');
            }
            Str result = dedent_docstring(str_view(&raw));
            str_free(&raw);
            return result;
        }
        if (id == definition) continue;
        // Only wrappers that keep the definition as the documented object.
        switch (node->k) {
        case JULIA_LSP_NODE_MacroCall: case JULIA_LSP_NODE_Doc: case JULIA_LSP_NODE_Const:
        case JULIA_LSP_NODE_Global: case JULIA_LSP_NODE_Function: case JULIA_LSP_NODE_Assign:
        case JULIA_LSP_NODE_Struct: case JULIA_LSP_NODE_Macro:
            break;
        default:
            return (Str)STR_INIT;
        }
    }
    return (Str)STR_INIT;
}

Str julia_lsp_signature_text(const JuliaLspSyntax *syntax, StrView text, int id) {
    Str result = STR_INIT;
    if (id < 0) return result;
    const JuliaLspNode *node = &syntax->nodes.items[id];
    if (!node->nkid) return result;
    switch (node->k) {
    case JULIA_LSP_NODE_Function: case JULIA_LSP_NODE_Assign:
        break;
    case JULIA_LSP_NODE_Macro:
        str_push(&result, '@');
        break;
    case JULIA_LSP_NODE_Struct:
        str_append_cstr(&result, node->flags & (1u << 5) ? "mutable struct " : "struct ");
        break;
    case JULIA_LSP_NODE_Abstract:
        str_append(&result, SV_LIT("abstract type "));
        break;
    case JULIA_LSP_NODE_Primitive:
        str_append(&result, SV_LIT("primitive type "));
        break;
    default:
        return result;
    }
    size_t prefix = result.len;
    int signature = (int)syntax->kids.items[node->kid0];
    StrView raw = node_text(syntax, text, signature);
    bool space = false;
    for (size_t i = 0; i < raw.len; ++i) {
        char c = raw.ptr[i];
        if (c == '\n' || c == '\t' || c == ' ' || c == '\r') {
            space = true;
        } else {
            if (space && result.len > prefix && result.ptr[result.len - 1] != '(' && c != ')' && c != ',')
                str_push(&result, ' ');
            str_push(&result, c);
            space = false;
        }
    }
    return result;
}

static StrView keep(Arena *arena, StrView text) {
    if (!text.len) return SV_LIT("");
    return sv_make(arena_strndup(arena, text.ptr, text.len), text.len);
}

static JuliaWireRange range_for(const Outline *outline, int id) {
    const JuliaLspNode *node = node_at(outline, id);
    JuliaWireRange range;
    julia_lsp_source_position(outline->source, node->b, &range.line, &range.column);
    julia_lsp_source_position(outline->source, node->e, &range.end_line, &range.end_column);
    return range;
}

static int emit_symbol(Outline *outline, int id, int name, int parent, int kind, StrView detail, bool macro) {
    StrView text = str_view(&outline->source->text);
    StrView label = name >= 0 ? node_text(outline->syntax, text, name) : SV_LIT("module");
    if (macro) {
        char *prefixed = arena_alloc(outline->arena, label.len + 1);
        prefixed[0] = '@';
        if (label.len) memcpy(prefixed + 1, label.ptr, label.len);
        label = sv_make(prefixed, label.len + 1);
    } else {
        label = keep(outline->arena, label);
    }
    JuliaWireRange range = range_for(outline, id);
    JuliaWireSymbol item = {
        .name = label, .detail = keep(outline->arena, detail), .range = range,
        .selection = name >= 0 ? range_for(outline, name) : range, .kind = kind, .parent = parent,
    };
    int result = (int)outline->items.len;
    array_push(&outline->items, item);
    return result;
}

static int emit_signature(Outline *outline, int id, int name, int parent, int kind, bool macro) {
    Str detail = julia_lsp_signature_text(outline->syntax, str_view(&outline->source->text), id);
    int result = emit_symbol(outline, id, name, parent, kind, str_view(&detail), macro);
    str_free(&detail);
    return result;
}

static int signature_name(const Outline *outline, int id) {
    for (;;) {
        const JuliaLspNode *node = node_at(outline, id);
        if ((node->k == JULIA_LSP_NODE_Where || node->k == JULIA_LSP_NODE_DColon) && node->nkid) {
            id = child_at(outline, node, 0);
        } else if (node->k == JULIA_LSP_NODE_Call && node->nkid) {
            return child_at(outline, node, 0);
        } else {
            return node->k == JULIA_LSP_NODE_Ident || node->k == JULIA_LSP_NODE_Var ? id : -1;
        }
    }
}

static int untyped_name(const Outline *outline, int id) {
    const JuliaLspNode *node = node_at(outline, id);
    return node->k == JULIA_LSP_NODE_DColon && node->nkid == 2 ? child_at(outline, node, 0) : id;
}

static void walk(Outline *outline, int id, int parent, bool top);

static void walk_type(Outline *outline, int id, int parent) {
    const JuliaLspNode *node = node_at(outline, id);
    if (!node->nkid) return;
    int name = child_at(outline, node, 0);
    const JuliaLspNode *head = node_at(outline, name);
    if (head->k == JULIA_LSP_NODE_Subtype && head->nkid == 2) name = child_at(outline, head, 0);
    head = node_at(outline, name);
    if (head->k == JULIA_LSP_NODE_Curly && head->nkid) name = child_at(outline, head, 0);
    if (node_at(outline, name)->k != JULIA_LSP_NODE_Ident) return;
    int type = emit_signature(outline, id, name, parent, SYMBOL_CLASS, false);
    if (node->k != JULIA_LSP_NODE_Struct || node->nkid < 2) return;

    const JuliaLspNode *body = node_at(outline, child_at(outline, node, 1));
    for (uint32_t i = 0; i < body->nkid; ++i) {
        int field = child_at(outline, body, i);
        const JuliaLspNode *def = node_at(outline, field);
        int name_id = field;
        if (def->k == JULIA_LSP_NODE_Assign && def->nkid == 2) {
            int lhs = child_at(outline, def, 0);
            if (node_at(outline, lhs)->k != JULIA_LSP_NODE_Call) name_id = lhs;
        }
        name_id = untyped_name(outline, name_id);
        if (node_at(outline, name_id)->k == JULIA_LSP_NODE_Ident)
            emit_symbol(outline, field, name_id, type, SYMBOL_FIELD, SV_LIT(""), false);
        else
            walk(outline, field, type, false);
    }
}

static void walk(Outline *outline, int id, int parent, bool top) {
    const JuliaLspNode *node = node_at(outline, id);
    switch (node->k) {
    case JULIA_LSP_NODE_Toplevel: case JULIA_LSP_NODE_Block: case JULIA_LSP_NODE_Doc:
        for (uint32_t i = 0; i < node->nkid; ++i) walk(outline, child_at(outline, node, i), parent, top);
        break;
    case JULIA_LSP_NODE_MacroCall:
        for (uint32_t i = 1; i < node->nkid; ++i) {
            int child = child_at(outline, node, i);
            JuliaLspNodeKind kind = node_at(outline, child)->k;
            if (kind == JULIA_LSP_NODE_Function || kind == JULIA_LSP_NODE_Struct || kind == JULIA_LSP_NODE_Assign ||
                kind == JULIA_LSP_NODE_Const || kind == JULIA_LSP_NODE_Macro)
                walk(outline, child, parent, top);
        }
        break;
    case JULIA_LSP_NODE_Module: {
        int name = -1, body = -1;
        for (uint32_t i = 0; i < node->nkid; ++i) {
            int child = child_at(outline, node, i);
            JuliaLspNodeKind kind = node_at(outline, child)->k;
            if (kind == JULIA_LSP_NODE_Ident && name < 0) name = child;
            if (kind == JULIA_LSP_NODE_Block) body = child;
        }
        int module = emit_symbol(outline, id, name, parent, SYMBOL_MODULE, SV_LIT("module"), false);
        if (body >= 0) walk(outline, body, module, true);
        break;
    }
    case JULIA_LSP_NODE_Function: case JULIA_LSP_NODE_Macro:
        if (node->nkid) {
            int name = signature_name(outline, child_at(outline, node, 0));
            if (name >= 0)
                emit_signature(outline, id, name, parent, SYMBOL_FUNCTION, node->k == JULIA_LSP_NODE_Macro);
        }
        break;
    case JULIA_LSP_NODE_Assign:
        if (node->nkid == 2) {
            int lhs = child_at(outline, node, 0);
            const JuliaLspNode *left = node_at(outline, lhs);
            if (left->k == JULIA_LSP_NODE_Call || left->k == JULIA_LSP_NODE_Where ||
                (left->k == JULIA_LSP_NODE_DColon && left->nkid == 2 &&
                 node_at(outline, child_at(outline, left, 0))->k == JULIA_LSP_NODE_Call)) {
                int name = signature_name(outline, lhs);
                if (name >= 0) emit_signature(outline, id, name, parent, SYMBOL_FUNCTION, false);
            } else if (top) {
                int name = untyped_name(outline, lhs);
                if (node_at(outline, name)->k == JULIA_LSP_NODE_Ident)
                    emit_symbol(outline, id, name, parent, SYMBOL_VARIABLE, SV_LIT(""), false);
            }
        }
        break;
    case JULIA_LSP_NODE_Const:
        for (uint32_t i = 0; i < node->nkid; ++i) {
            const JuliaLspNode *child = node_at(outline, child_at(outline, node, i));
            if (child->k == JULIA_LSP_NODE_Assign && child->nkid == 2) {
                int name = untyped_name(outline, child_at(outline, child, 0));
                if (node_at(outline, name)->k == JULIA_LSP_NODE_Ident)
                    emit_symbol(outline, id, name, parent, SYMBOL_CONSTANT, SV_LIT("const"), false);
            }
        }
        break;
    case JULIA_LSP_NODE_Struct: case JULIA_LSP_NODE_Abstract: case JULIA_LSP_NODE_Primitive:
        walk_type(outline, id, parent);
        break;
    default:
        break;
    }
}

JuliaWireSymbol *julia_lsp_collect_symbols(const JuliaLspSyntax *syntax, const JuliaLspSource *source,
                                          Arena *arena, size_t *count) {
    Outline outline = {.syntax = syntax, .source = source, .arena = arena};
    if (syntax->root >= 0) walk(&outline, syntax->root, -1, true);

    *count = outline.items.len;
    JuliaWireSymbol *result = NULL;
    if (outline.items.len) {
        size_t bytes = outline.items.len * sizeof(*result);
        result = arena_alloc(arena, bytes);
        memcpy(result, outline.items.items, bytes);
    }
    array_free(&outline.items);
    return result;
}
