#include "python_node_queries.h"

typedef bool (*NodeVisitor)(const PyNode *node, PyPos pos, void *result);

static bool visit(const PyNode *node, PyPos pos, NodeVisitor fn, void *result) {
    if (!node) return false;
    if (fn(node, pos, result)) return true;
    const PyNodeArray *groups[] = {
        &node->kids, &node->targets, &node->body, &node->orelse, &node->finalbody,
        &node->handlers, &node->decorators, &node->params,
    };
    for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); ++i) {
        const PyNodeArray *children = groups[i];
        for (size_t j = 0; j < children->len; ++j) {
            if (visit(children->items[j], pos, fn, result)) return true;
        }
    }
    return false;
}

static bool in_span(PyPos pos, PyPos start, PyPos end) {
    if (pos.line < start.line || pos.line > end.line) return false;
    if (pos.line == start.line && pos.col < start.col) return false;
    return pos.line != end.line || pos.col <= end.col;
}

static void consider_name(const PyNode *node, PyPos pos, PyPos name_pos, StrView name, size_t span,
                          PythonNameHit *hit) {
    PyPos end = {name_pos.line, name_pos.col + (int)span};
    if (!name.len || !in_span(pos, name_pos, end)) return;
    bool attribute = node->kind == PY_NODE_ATTRIBUTE;
    *hit = (PythonNameHit){
        .owner = attribute && node->kids.len ? node->kids.items[0] : NULL,
        .name = name, .pos = {name_pos.line, name_pos.col}, .end_col = end.col, .found = true, .is_attribute = attribute,
    };
}

static bool name_hit(const PyNode *node, PyPos pos, void *result) {
    PythonNameHit *hit = result;
    StrView name = str_view(&node->name);
    switch (node->kind) {
    case PY_NODE_NAME:
        consider_name(node, pos, node->start, name, name.len, hit);
        break;
    case PY_NODE_ALIAS:
        if (node->str_value.len) {
            StrView alias = str_view(&node->str_value);
            PyPos as_pos = {node->end.line, node->end.col - (int)alias.len};
            consider_name(node, pos, node->name_pos, alias, name.len, hit);
            consider_name(node, pos, as_pos, alias, alias.len, hit);
            break;
        }
        consider_name(node, pos, node->name_pos, name, name.len, hit);
        break;
    case PY_NODE_ATTRIBUTE:
    case PY_NODE_FUNCTION_DEF:
    case PY_NODE_CLASS_DEF:
    case PY_NODE_PARAM:
        consider_name(node, pos, node->name_pos, name, name.len, hit);
        break;
    default:
        break;
    }
    return false;
}

PythonNameHit python_node_name_at(const PyNode *node, PyPos pos) {
    PythonNameHit hit = {0};
    visit(node, pos, name_hit, &hit);
    return hit;
}

static bool interpolation_hit(const PyNode *node, PyPos pos, void *result) {
    (void)result;
    if (node->kind != PY_NODE_F_STRING) return false;
    for (size_t i = 0; i < node->kids.len; ++i) {
        const PyNode *part = node->kids.items[i];
        if (in_span(pos, part->start, part->end)) return true;
    }
    return false;
}

bool python_node_in_interpolation(const PyNode *node, PyPos pos) {
    return visit(node, pos, interpolation_hit, NULL);
}

static bool receiver_hit(const PyNode *node, PyPos dot, void *result) {
    if (node->kind == PY_NODE_ATTRIBUTE && node->kids.len) {
        const PyNode *owner = node->kids.items[0];
        const PyNode **receiver = result;
        if (owner->end.line == dot.line && owner->end.col == dot.col) *receiver = owner;
    }
    return false;
}

const PyNode *python_node_receiver_at_dot(const PyNode *node, PyPos dot) {
    const PyNode *receiver = NULL;
    visit(node, dot, receiver_hit, &receiver);
    return receiver;
}

static bool token_contains(const PythonToken *token, PythonPosition pos, bool inclusive) {
    if (pos.line < token->start.line || pos.line > token->end.line) return false;
    if (pos.line == token->start.line && pos.col < token->start.col) return false;
    if (pos.line != token->end.line) return true;
    return inclusive ? pos.col <= token->end.col : pos.col < token->end.col;
}

bool python_cursor_in_text(const PyNode *module, const PythonLexResult *lex, PythonPosition pos) {
    for (size_t i = 0; i < lex->comments.len; ++i) {
        const PythonComment *comment = &lex->comments.items[i];
        if (comment->line == pos.line && pos.col > comment->col) return true;
    }
    for (size_t i = 0; i < lex->tokens.len; ++i) {
        const PythonToken *token = &lex->tokens.items[i];
        if (token->kind != PY_TOKEN_STRING || !token_contains(token, pos, false)) continue;
        StrView prefix = str_view(&token->str_prefix);
        bool interpolates = sv_find_char(prefix, 'f', 0) != SV_NPOS || sv_find_char(prefix, 't', 0) != SV_NPOS;
        return !interpolates || !python_node_in_interpolation(module, (PyPos){pos.line, pos.col});
    }
    return false;
}

const PythonToken *python_cursor_keyword(const PythonTokens *tokens, PythonPosition pos) {
    for (size_t i = 0; i < tokens->len; ++i) {
        const PythonToken *token = &tokens->items[i];
        if (token->kind == PY_TOKEN_KEYWORD && token_contains(token, pos, true)) return token;
    }
    return NULL;
}
