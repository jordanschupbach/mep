#include "octave_expr.h"

#include <stdlib.h>

static bool one_of(StrView text, const char *const *entries, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(text, entries[i])) return true;
    return false;
}

bool octave_assignment_operator(OctaveTokenKind kind, StrView text) {
    static const char *const ops[] = {"=", "+=", "-=", "*=", "/=", "\\=", "^=", ".*=", "./=", ".\\=", ".^=", "&=", "|="};
    return kind == OCTAVE_TOKEN_Op && one_of(text, ops, sizeof(ops) / sizeof(*ops));
}

bool octave_prefix_operator(OctaveTokenKind kind, StrView text) {
    static const char *const ops[] = {"+", "-", "~", "!", "++", "--"};
    return kind == OCTAVE_TOKEN_Op && one_of(text, ops, sizeof(ops) / sizeof(*ops));
}

int octave_logical_precedence(OctaveTokenKind kind, StrView text) {
    if (kind != OCTAVE_TOKEN_Op) return -1;
    if (sv_eq_cstr(text, "||")) return 1;
    if (sv_eq_cstr(text, "&&")) return 2;
    if (sv_eq_cstr(text, "|")) return 3;
    if (sv_eq_cstr(text, "&")) return 4;
    static const char *const relations[] = {"<", "<=", "==", "!=", "~=", ">=", ">"};
    return one_of(text, relations, sizeof(relations) / sizeof(*relations)) ? 5 : -1;
}

OctaveOperatorRole octave_operator_role(OctaveTokenKind kind, StrView text, int min_prec) {
    if (kind != OCTAVE_TOKEN_Op) return OCTAVE_OP_NONE;
    if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "{")) return OCTAVE_OP_INDEX;
    if (sv_eq_cstr(text, ".")) return OCTAVE_OP_FIELD;
    if (min_prec <= 5 && (sv_eq_cstr(text, "++") || sv_eq_cstr(text, "--"))) return OCTAVE_OP_INCREMENT;
    if (min_prec <= 4) {
        if (sv_eq_cstr(text, "'") || sv_eq_cstr(text, ".'")) return OCTAVE_OP_TRANSPOSE;
        if (sv_eq_cstr(text, "^") || sv_eq_cstr(text, ".^")) return OCTAVE_OP_POWER;
    }
    static const char *const products[] = {"*", "/", "\\", ".*", "./", ".\\"};
    if (min_prec <= 2 && one_of(text, products, sizeof(products) / sizeof(*products))) return OCTAVE_OP_PRODUCT;
    if (min_prec <= 1 && (sv_eq_cstr(text, "+") || sv_eq_cstr(text, "-"))) return OCTAVE_OP_SUM;
    return OCTAVE_OP_NONE;
}

static const OctaveAstNode *node(const OctaveExprView *view, int id) { return &view->ast->items[id]; }

static const OctaveAstNode *unparen(const OctaveExprView *view, int id) {
    const OctaveAstNode *n = node(view, id);
    while (n->kind == OCTAVE_NODE_Paren && n->kids.len) n = node(view, n->kids.items[0]);
    return n;
}

static bool constant(const OctaveExprView *view, int id) {
    const OctaveAstNode *n = node(view, id);
    switch (n->kind) {
    case OCTAVE_NODE_Number: case OCTAVE_NODE_String:
        return true;
    case OCTAVE_NODE_Paren:
        return n->kids.len && constant(view, n->kids.items[0]);
    case OCTAVE_NODE_Range: case OCTAVE_NODE_Matrix: case OCTAVE_NODE_Cell: case OCTAVE_NODE_Row:
        for (size_t i = 0; i < n->kids.len; ++i)
            if (!constant(view, n->kids.items[i])) return false;
        return true;
    default:
        return false;
    }
}

static bool scalar(const OctaveExprView *view, int id, double *value) {
    const OctaveAstNode *n = unparen(view, id);
    if (n->kind == OCTAVE_NODE_Number) {
        StrView text = str_view(&view->tokens->items[n->tok].text);
        // Numeric token text borrowed from the parser is NUL terminated.
        char *end;
        *value = strtod(text.ptr, &end);
        return end != text.ptr;
    }
    if (n->kind == OCTAVE_NODE_String) {
        StrView text = str_view(&view->tokens->items[n->tok].text);
        if (text.len == 1) {
            *value = (unsigned char)text.ptr[0];
            return true;
        }
    }
    return false;
}

static bool empty_constant(const OctaveExprView *view, int id) {
    const OctaveAstNode *n = unparen(view, id);
    switch (n->kind) {
    case OCTAVE_NODE_String:
        return !str_view(&view->tokens->items[n->tok].text).len;
    case OCTAVE_NODE_Cell:
        for (size_t i = 0; i < n->kids.len; ++i)
            if (node(view, n->kids.items[i])->kids.len) return false;
        return true;
    case OCTAVE_NODE_Matrix:
        for (size_t i = 0; i < n->kids.len; ++i) {
            const OctaveAstNode *row = node(view, n->kids.items[i]);
            for (size_t j = 0; j < row->kids.len; ++j)
                if (!empty_constant(view, row->kids.items[j])) return false;
        }
        return true;
    case OCTAVE_NODE_Range: {
        double begin, end, increment = 1;
        if (n->kids.len != 2 && n->kids.len != 3) return false;
        if (!scalar(view, n->kids.items[0], &begin) ||
            (n->kids.len == 3 && !scalar(view, n->kids.items[1], &increment)) ||
            !scalar(view, n->kids.items[n->kids.len - 1], &end)) return false;
        return increment == 0 || (increment > 0 && begin > end) || (increment < 0 && begin < end);
    }
    default:
        return false;
    }
}

OctaveAssignmentTargets octave_assignment_targets(const OctaveExprView *view, int lhs) {
    const OctaveAstNode *n = node(view, lhs);
    if (n->kind == OCTAVE_NODE_Matrix && n->kids.len == 1) {
        const OctaveAstNode *row = node(view, n->kids.items[0]);
        return (OctaveAssignmentTargets){.items = row->kids.items, .count = row->kids.len, .single = -1};
    }
    return (OctaveAssignmentTargets){.count = 1, .single = lhs};
}

int octave_assignment_name(const OctaveExprView *view, int id) {
    const OctaveAstNode *n = unparen(view, id);
    while (n->kind == OCTAVE_NODE_Index || n->kind == OCTAVE_NODE_Field || n->kind == OCTAVE_NODE_DynField) {
        if (!n->kids.len) return -1;
        n = unparen(view, n->kids.items[0]);
    }
    return n->kind == OCTAVE_NODE_Identifier ? n->tok : -1;
}

OctaveAssignmentStatus octave_assignment_validate(const OctaveExprView *view, int lhs) {
    if (constant(view, lhs))
        return empty_constant(view, lhs) ? OCTAVE_ASSIGNMENT_EMPTY : OCTAVE_ASSIGNMENT_CONSTANT;
    OctaveAssignmentTargets elements = octave_assignment_targets(view, lhs);
    for (size_t i = 0; i < elements.count; ++i) {
        OctaveNodeKind kind = unparen(view, elements.single >= 0 ? elements.single : elements.items[i])->kind;
        if (kind != OCTAVE_NODE_Identifier && kind != OCTAVE_NODE_Tilde && kind != OCTAVE_NODE_Index &&
            kind != OCTAVE_NODE_Field && kind != OCTAVE_NODE_DynField) return OCTAVE_ASSIGNMENT_INVALID;
    }
    return OCTAVE_ASSIGNMENT_OK;
}

bool octave_array_contains_tilde(const OctaveExprView *view, int id) {
    const OctaveAstNode *n = node(view, id);
    for (size_t i = 0; i < n->kids.len; ++i) {
        const OctaveAstNode *row = node(view, n->kids.items[i]);
        for (size_t j = 0; j < row->kids.len; ++j)
            if (node(view, row->kids.items[j])->kind == OCTAVE_NODE_Tilde) return true;
    }
    return false;
}
