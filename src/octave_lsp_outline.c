#include "octave_lsp_outline.h"

#include "base/sort.h"
#include "octave_lsp_navigation.h"

enum {
    SYMBOL_CLASS = 5,
    SYMBOL_METHOD = 6,
    SYMBOL_PROPERTY = 7,
    SYMBOL_FUNCTION = 12,
    SYMBOL_CONSTANT = 14,
    SYMBOL_KEY = 20
};

static StrView token_text(const OctaveTokenBuffer *tokens, int tok) {
    return str_view(&tokens->items[tok].text);
}

static size_t parameters(const OctaveAst *nodes, const OctaveTokenBuffer *tokens, int list, Str *out) {
    if (list < 0) return 0;
    size_t count = 0;
    const OctaveAstChildren kids = nodes->items[list].kids;
    for (size_t i = 0; i < kids.len; ++i) {
        const int child = kids.items[i];
        const OctaveAstNode *entry = &nodes->items[child];
        StrView name;
        if (entry->kind == OCTAVE_NODE_Tilde) {
            name = SV_LIT("~");
        } else {
            const int id = entry->kind == OCTAVE_NODE_DeclElt ? entry->name : child;
            if (id < 0 || nodes->items[id].tok < 0) continue;
            name = token_text(tokens, nodes->items[id].tok);
        }
        if (count++) str_append(out, SV_LIT(", "));
        str_append(out, name);
    }
    return count;
}

void octave_lsp_function_signature(const OctaveAst *nodes, const OctaveTokenBuffer *tokens,
                                   int index, StrView name, Str *out) {
    const OctaveAstChildren kids = nodes->items[index].kids;
    if (kids.len > 1) {
        Str outputs = {0};
        const size_t count = parameters(nodes, tokens, kids.items[1], &outputs);
        if (count) {
            if (count > 1) str_push(out, '[');
            str_append(out, str_view(&outputs));
            if (count > 1) str_push(out, ']');
            str_append(out, SV_LIT(" = "));
        }
        str_free(&outputs);
    }
    str_append(out, name);
    str_append(out, SV_LIT(" ("));
    if (kids.len) parameters(nodes, tokens, kids.items[0], out);
    str_push(out, ')');
}

static bool node_range(const OctaveLspOutlineInput *input, int node, OctaveLspRange *range) {
    return octave_lsp_node_range(&input->nodes->items[node], input->tokens, input->line_starts,
                                 input->line_count, range);
}

static void name_and_selection(const OctaveLspOutlineInput *input, int tok, OctaveLspNativeSymbol *symbol) {
    str_set(&symbol->name, token_text(input->tokens, tok));
    octave_lsp_name_range(&input->tokens->items[tok], &symbol->selection);
}

static void symbol_name(const OctaveLspOutlineInput *input, const OctaveAstNode *node, StrView fallback,
                        OctaveLspNativeSymbol *symbol) {
    const int tok = node->name >= 0 ? input->nodes->items[node->name].tok : -1;
    if (tok >= 0) {
        name_and_selection(input, tok, symbol);
    } else {
        str_set(&symbol->name, fallback);
        symbol->selection = symbol->range;
    }
}

static void visit(const OctaveLspOutlineInput *input, int index, int parent, OctaveLspSymbolList *out);

static void visit_function(const OctaveLspOutlineInput *input, int index, int parent, OctaveLspSymbolList *out) {
    const OctaveAstNode *node = &input->nodes->items[index];
    OctaveLspNativeSymbol symbol = {.parent = parent};
    if (!node_range(input, index, &symbol.range)) return;
    symbol_name(input, node, SV_LIT("(function)"), &symbol);
    const StrView name = str_view(&symbol.name);
    if (node->name >= 0 && (sv_eq_cstr(name, "get") || sv_eq_cstr(name, "set"))) {
        const OctaveAstNode *identifier = &input->nodes->items[node->name];
        if (identifier->first >= 0) {
            node_range(input, node->name, &symbol.selection);
            str_push(&symbol.name, '.');
            str_append(&symbol.name, token_text(input->tokens, identifier->tok));
        }
    }
    for (size_t i = 0; i < input->analysis->functions.len; ++i) {
        const OctaveLspFunction *function = &input->analysis->functions.items[i];
        if (function->node != index) continue;
        str_set(&symbol.detail, SV_LIT("function "));
        octave_lsp_function_signature(input->nodes, input->tokens, index, function->name, &symbol.detail);
    }
    symbol.kind = parent >= 0 && out->items[parent].kind == SYMBOL_CLASS ? SYMBOL_METHOD : SYMBOL_FUNCTION;
    const int own_index = (int)out->len;
    array_push(out, symbol);
    if (node->kids.len > 2) visit(input, node->kids.items[2], own_index, out);
}

static void visit_class_block(const OctaveLspOutlineInput *input, const OctaveAstNode *node, int parent,
                              OctaveLspSymbolList *out) {
    const StrView keyword = node->tok >= 0 ? token_text(input->tokens, node->tok) : SV_LIT("");
    for (size_t i = 0; i < node->kids.len; ++i) {
        const int index = node->kids.items[i];
        const OctaveAstNode *child = &input->nodes->items[index];
        if (child->kind == OCTAVE_NODE_Function) {
            visit_function(input, index, parent, out);
            continue;
        }
        if ((child->kind != OCTAVE_NODE_Property && child->kind != OCTAVE_NODE_EnumItem) || !child->kids.len) continue;
        const int tok = input->nodes->items[child->kids.items[0]].tok;
        if (tok < 0) continue;
        OctaveLspNativeSymbol symbol = {.parent = parent};
        name_and_selection(input, tok, &symbol);
        if (!node_range(input, index, &symbol.range)) symbol.range = symbol.selection;
        symbol.kind = sv_eq_cstr(keyword, "events") ? SYMBOL_KEY :
                      sv_eq_cstr(keyword, "enumeration") ? SYMBOL_CONSTANT : SYMBOL_PROPERTY;
        str_set(&symbol.detail, keyword);
        array_push(out, symbol);
    }
}

static void visit(const OctaveLspOutlineInput *input, int index, int parent, OctaveLspSymbolList *out) {
    if (index < 0) return;
    const OctaveAstNode *node = &input->nodes->items[index];
    switch (node->kind) {
    case OCTAVE_NODE_Function:
        visit_function(input, index, parent, out);
        return;
    case OCTAVE_NODE_Classdef: {
        OctaveLspNativeSymbol symbol = {.parent = parent, .kind = SYMBOL_CLASS};
        if (!node_range(input, index, &symbol.range)) return;
        symbol_name(input, node, SV_LIT("(classdef)"), &symbol);
        str_set(&symbol.detail, SV_LIT("classdef"));
        parent = (int)out->len;
        array_push(out, symbol);
        break;
    }
    case OCTAVE_NODE_ClassBlock:
        visit_class_block(input, node, parent, out);
        return;
    default:
        break;
    }
    for (size_t i = 0; i < node->kids.len; ++i) visit(input, node->kids.items[i], parent, out);
}

void octave_lsp_symbols(const OctaveLspOutlineInput *input, OctaveLspSymbolList *out) {
    visit(input, input->root, -1, out);
}

void octave_lsp_symbols_free(OctaveLspSymbolList *out) {
    for (size_t i = 0; i < out->len; ++i) {
        str_free(&out->items[i].name);
        str_free(&out->items[i].detail);
    }
    array_free(out);
}

static int compare_folds(const void *left, const void *right, void *context) {
    (void)context;
    const OctaveLspNativeFold *a = left, *b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    return (a->end < b->end) - (a->end > b->end);
}

void octave_lsp_folds(const OctaveLspOutlineInput *input, const OctaveLexComment *comments,
                      size_t count, OctaveLspFoldList *out) {
    for (size_t i = 0; i < input->nodes->len; ++i) {
        switch (input->nodes->items[i].kind) {
        case OCTAVE_NODE_Function:
        case OCTAVE_NODE_Classdef:
        case OCTAVE_NODE_ClassBlock:
        case OCTAVE_NODE_If:
        case OCTAVE_NODE_Switch:
        case OCTAVE_NODE_While:
        case OCTAVE_NODE_DoUntil:
        case OCTAVE_NODE_For:
        case OCTAVE_NODE_Try:
        case OCTAVE_NODE_Unwind:
        case OCTAVE_NODE_Spmd:
        case OCTAVE_NODE_ArgumentsBlock: {
            OctaveLspRange range;
            if (node_range(input, (int)i, &range) && range.end_line > range.line) {
                const OctaveLspNativeFold fold = {.start = range.line, .end = range.end_line};
                array_push(out, fold);
            }
            break;
        }
        default:
            break;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const OctaveLexComment *first = &comments[i];
        int end = first->end_line;
        if (!first->block) {
            if (!first->full_line) continue;
            while (i + 1 < count && !comments[i + 1].block && comments[i + 1].full_line &&
                   comments[i + 1].line == comments[i].line + 1) ++i;
            end = comments[i].line;
        }
        if (end > first->line) {
            const OctaveLspNativeFold fold = {.start = first->line, .end = end, .comment = true};
            array_push(out, fold);
        }
    }
    sort_like_std(out->items, out->len, sizeof(*out->items), compare_folds, NULL);
}
