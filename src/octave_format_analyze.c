// AST-based indentation, statement terminators, and bracket fixes.
#include "octave_format_analyze.h"

#include "base/mem.h"

typedef struct EosSpec {
    int header_end;
    bool semi;
    int level;
    bool causes;
} EosSpec;

typedef struct TokenLink {
    int level;
    bool causes, fn_end;
} TokenLink;

typedef struct LayoutAnalyzer {
    const OctaveParseResult *parsed;
    OctaveLayoutLexTokens *tokens;
    TokenLink *links;
    int *layout_index, *view_pos;
    ARRAY(int) view;
    ARRAY(EosSpec) eos;
    bool add_semicolons;
} LayoutAnalyzer;

static bool is_ket(OctaveLayoutKind kind) {
    return kind == OCTAVE_LAYOUT_Ket || kind == OCTAVE_LAYOUT_MKet || kind == OCTAVE_LAYOUT_CKet;
}

static const OctaveAstNode *node_at(const LayoutAnalyzer *a, int i) { return &a->parsed->nodes.items[(size_t)i]; }
static const OctaveLexToken *token_at(const LayoutAnalyzer *a, int i) { return &a->parsed->tokens.items[(size_t)i]; }
static bool is_sep(const LayoutAnalyzer *a, int i) {
    const OctaveLexToken *t = token_at(a, i);
    return t->synthetic || t->kind == OCTAVE_TOKEN_Newline || t->kind == OCTAVE_TOKEN_Comma ||
           t->kind == OCTAVE_TOKEN_Semi || t->kind == OCTAVE_TOKEN_Eof ||
           (t->kind == OCTAVE_TOKEN_Op && (sv_eq_cstr(str_view(&t->text), ",") || sv_eq_cstr(str_view(&t->text), ";")));
}
static void fill(LayoutAnalyzer *a, int first, int last, int level, bool causes) {
    if (first < 0 || last < first) return;
    for (int i = first; i <= last && (size_t)i < a->parsed->tokens.len; i++) {
        a->links[(size_t)i].level = level;
        a->links[(size_t)i].causes = causes;
    }
}
static void set_token(LayoutAnalyzer *a, int tok, int level, bool causes) {
    if (tok < 0 || (size_t)tok >= a->parsed->tokens.len) return;
    a->links[(size_t)tok].level = level;
    a->links[(size_t)tok].causes = causes;
}
// The last non-separator token in [from, to).
static int header_end(const LayoutAnalyzer *a, int from, int to) {
    int last = -1;
    for (int i = from; i < to && (size_t)i < a->parsed->tokens.len; i++)
        if (!is_sep(a, i)) last = i;
    return last;
}
static void add_eos(LayoutAnalyzer *a, int header_end, bool semi, int level, bool causes) {
    if (header_end < 0) return;
    EosSpec e;
    e.header_end = header_end;
    e.semi = semi;
    e.level = level;
    e.causes = causes;
    array_push(&a->eos, e);
}
// The first token of a body (a StatementList), or `fallback`.
static int body_start(const LayoutAnalyzer *a, int body, int fallback) {
    if (body < 0) return fallback;
    const OctaveAstNode *list = node_at(a, body);
    if (list->first < 0 || !list->kids.len) return fallback;
    return node_at(a, list->kids.items[0])->first;
}
// The first keyword token with this text in [from, to].
static int find_keyword(const LayoutAnalyzer *a, int from, int to, const char *w) {
    for (int i = from; i <= to && i >= 0 && (size_t)i < a->parsed->tokens.len; i++)
        if (token_at(a, i)->kind == OCTAVE_TOKEN_Keyword && sv_eq_cstr(str_view(&token_at(a, i)->text), w)) return i;
    return -1;
}
static int end_token(const LayoutAnalyzer *a, const OctaveAstNode *n) {
    if (n->last >= 0 && token_at(a, n->last)->kind == OCTAVE_TOKEN_Keyword &&
        octave_end_type(str_view(&token_at(a, n->last)->text)) != OCTAVE_END_NONE)
        return n->last;
    return -1;
}

static void walk(LayoutAnalyzer *a, const OctaveAstNode *n, int level);

static void walk_list(LayoutAnalyzer *a, int list, int level) {
    if (list < 0) return;
    for (size_t child = 0; child < node_at(a, list)->kids.len; ++child) {
        const int k = node_at(a, list)->kids.items[child];
        walk(a, node_at(a, k), level);
    }
}
static void walk(LayoutAnalyzer *a, const OctaveAstNode *n, int level) {
    switch (n->kind) {
    case OCTAVE_NODE_StatementList:
        for (size_t child = 0; child < n->kids.len; ++child) {
            const int k = n->kids.items[child];
            walk(a, node_at(a, k), level);
        }
        return;
    case OCTAVE_NODE_If: {
        fill(a, n->first, n->last, level + 1, false);
        for (size_t c = 0; c < n->kids.len; c++) {
            const OctaveAstNode *cl = node_at(a, n->kids.items[c]);
            const int next = c + 1 < n->kids.len ? node_at(a, n->kids.items[c + 1])->first
                                                 : (end_token(a, n) >= 0 ? end_token(a, n) : n->last + 1);
            if (cl->kind == OCTAVE_NODE_IfClause) {
                set_token(a, cl->tok, level, true);
                const int body = cl->kids.len > 1 ? cl->kids.items[1] : -1;
                const int bs = body_start(a, body, next);
                add_eos(a, header_end(a, cl->tok, bs), false, level, true);
                walk_list(a, body, level + 1);
            } else {
                set_token(a, cl->first, level, true);
                const int body = (cl->kids.len == 0) ? -1 : cl->kids.items[0];
                const int bs = body_start(a, body, next);
                add_eos(a, header_end(a, cl->first, bs), false, level, true);
                walk_list(a, body, level + 1);
            }
        }
        const int e = end_token(a, n);
        if (e >= 0) {
            set_token(a, e, level, false);
            add_eos(a, e, false, level, false);
        }
        return;
    }
    case OCTAVE_NODE_Switch: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        const int first_case = n->kids.len > 1 ? node_at(a, n->kids.items[1])->first
                                               : (end_token(a, n) >= 0 ? end_token(a, n) : n->last + 1);
        add_eos(a, header_end(a, n->first, first_case), false, level, true);
        for (size_t c = 1; c < n->kids.len; c++) {
            const OctaveAstNode *cl = node_at(a, n->kids.items[c]);
            const int next = c + 1 < n->kids.len ? node_at(a, n->kids.items[c + 1])->first
                                                 : (end_token(a, n) >= 0 ? end_token(a, n) : n->last + 1);
            fill(a, cl->first, cl->last, level + 2, false);
            set_token(a, cl->first, level + 1, true);
            const int body = cl->kind == OCTAVE_NODE_Case ? (cl->kids.len > 1 ? cl->kids.items[1] : -1)
                                                          : ((cl->kids.len == 0) ? -1 : cl->kids.items[0]);
            const int bs = body_start(a, body, next);
            add_eos(a, header_end(a, cl->first, bs), false, level + 1, true);
            walk_list(a, body, level + 2);
        }
        const int e = end_token(a, n);
        if (e >= 0) {
            set_token(a, e, level, true);
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_While:
    case OCTAVE_NODE_For:
    case OCTAVE_NODE_Spmd: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        const int body = n->kind == OCTAVE_NODE_While ? (n->kids.len > 1 ? n->kids.items[1] : -1)
                         : n->kind == OCTAVE_NODE_For ? (n->kids.len > 2 ? n->kids.items[2] : -1)
                                                      : ((n->kids.len == 0) ? -1 : n->kids.items[0]);
        const int e = end_token(a, n);
        const int bs = body_start(a, body, e >= 0 ? e : n->last + 1);
        add_eos(a, header_end(a, n->first, bs), false, level, true);
        walk_list(a, body, level + 1);
        if (e >= 0) {
            set_token(a, e, level, true);
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_DoUntil: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        const int body = (n->kids.len == 0) ? -1 : n->kids.items[0];
        const int cond = n->kids.len > 1 ? n->kids.items[1] : -1;
        const int until = cond >= 0 ? find_keyword(a, node_at(a, body)->last >= 0 ? node_at(a, body)->last : n->first,
                                                   node_at(a, cond)->first, "until")
                                    : -1;
        const int bs = body_start(a, body, until >= 0 ? until : n->last + 1);
        add_eos(a, header_end(a, n->first, bs), false, level, true);
        walk_list(a, body, level + 1);
        if (until >= 0) {
            set_token(a, until, level, false);
            add_eos(a, header_end(a, until, n->last + 1), false, level, false);
        }
        return;
    }
    case OCTAVE_NODE_Try:
    case OCTAVE_NODE_Unwind: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        const int body = (n->kids.len == 0) ? -1 : n->kids.items[0];
        const int e = end_token(a, n);
        int second = -1, second_body = -1;
        if (n->kind == OCTAVE_NODE_Try && n->kids.len > 1) {
            second = node_at(a, n->kids.items[1])->first;
            second_body =
                (node_at(a, n->kids.items[1])->kids.len == 0) ? -1 : node_at(a, n->kids.items[1])->kids.items[0];
        } else if (n->kind == OCTAVE_NODE_Unwind && n->kids.len > 1) {
            second = find_keyword(a, n->first, n->last, "unwind_protect_cleanup");
            second_body = n->kids.items[1];
        }
        const int bs = body_start(a, body, second >= 0 ? second : (e >= 0 ? e : n->last + 1));
        add_eos(a, header_end(a, n->first, bs), false, level, true);
        walk_list(a, body, level + 1);
        if (second >= 0) {
            set_token(a, second, level, true);
            const int bs2 = body_start(a, second_body, e >= 0 ? e : n->last + 1);
            add_eos(a, header_end(a, second, bs2), false, level, true);
            walk_list(a, second_body, level + 1);
        }
        if (e >= 0) {
            set_token(a, e, level, true);
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_Function: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        const int body = n->kids.len > 2 ? n->kids.items[2] : -1;
        const int e = n->explicit_end ? end_token(a, n) : -1;
        int bs = -1;
        if (body >= 0) {
            for (size_t child = 0; child < node_at(a, body)->kids.len; ++child) {
                const int k = node_at(a, body)->kids.items[child];
                if (node_at(a, k)->first >= 0) {
                    bs = node_at(a, k)->first;
                    break;
                }
            }
        }
        if (bs < 0) bs = e >= 0 ? e : n->last + 1;
        add_eos(a, header_end(a, n->first, bs), false, level + 1, false);
        if (body >= 0) {
            for (size_t child = 0; child < node_at(a, body)->kids.len; ++child) {
                const int k = node_at(a, body)->kids.items[child];
                const OctaveAstNode *st = node_at(a, k);
                // A function after an end-less one is its sibling, not nested.
                if (st->kind == OCTAVE_NODE_Function && !n->explicit_end)
                    walk(a, st, level);
                else
                    walk(a, st, level + 1);
            }
        }
        if (e >= 0) {
            set_token(a, e, level, true);
            a->links[(size_t)e].fn_end = true;
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_Classdef: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        int first_block = -1;
        for (size_t child = 0; child < n->kids.len; ++child) {
            const int k = n->kids.items[child];
            if (node_at(a, k)->kind == OCTAVE_NODE_ClassBlock) {
                first_block = node_at(a, k)->first;
                break;
            }
        }
        const int e = end_token(a, n);
        add_eos(a, header_end(a, n->first, first_block >= 0 ? first_block : (e >= 0 ? e : n->last + 1)), false, level,
                true);
        for (size_t child = 0; child < n->kids.len; ++child) {
            const int k = n->kids.items[child];
            const OctaveAstNode *b = node_at(a, k);
            if (b->kind != OCTAVE_NODE_ClassBlock) continue;
            fill(a, b->first, b->last, level + 2, false);
            set_token(a, b->first, level + 1, true);
            const int be = end_token(a, b);
            int first_item = -1;
            for (size_t member = 0; member < b->kids.len; ++member) {
                const int it = b->kids.items[member];
                if (node_at(a, it)->kind != OCTAVE_NODE_Attr && node_at(a, it)->first >= 0) {
                    first_item = node_at(a, it)->first;
                    break;
                }
            }
            add_eos(a, header_end(a, b->first, first_item >= 0 ? first_item : (be >= 0 ? be : b->last + 1)), false,
                    level + 1, true);
            for (size_t member = 0; member < b->kids.len; ++member) {
                const int it = b->kids.items[member];
                const OctaveAstNode *item = node_at(a, it);
                if (item->kind == OCTAVE_NODE_Function) {
                    walk(a, item, level + 2);
                } else if (item->kind != OCTAVE_NODE_Attr && item->first >= 0) {
                    fill(a, item->first, item->last, level + 2, false);
                    add_eos(a, header_end(a, item->first, item->last + 1), false, level + 2, false);
                }
            }
            if (be >= 0) {
                set_token(a, be, level + 1, true);
                add_eos(a, be, false, level + 1, true);
            }
        }
        if (e >= 0) {
            set_token(a, e, level, true);
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_ArgumentsBlock: {
        fill(a, n->first, n->last, level + 1, false);
        set_token(a, n->first, level, true);
        for (size_t child = 0; child < n->kids.len; ++child) {
            const int k = n->kids.items[child];
            const OctaveAstNode *arg = node_at(a, k);
            if (arg->first >= 0) add_eos(a, header_end(a, arg->first, arg->last + 1), false, level + 1, false);
        }
        const int e = end_token(a, n);
        if (e >= 0) {
            set_token(a, e, level, true);
            add_eos(a, e, false, level, true);
        }
        return;
    }
    case OCTAVE_NODE_ExprStmt:
    case OCTAVE_NODE_Assign:
    case OCTAVE_NODE_Command: {
        fill(a, n->first, n->last, level, false);
        add_eos(a, header_end(a, n->first, n->last + 1), true, level, false);
        return;
    }
    case OCTAVE_NODE_Decl: {
        fill(a, n->first, n->last, level, false);
        add_eos(a, header_end(a, n->first, n->last + 1), false, level, false);
        return;
    }
    default:
        fill(a, n->first, n->last, level, false);
        add_eos(a, header_end(a, n->first, n->last + 1), false, level, false);
        return;
    }
}

// m_parser.py's parse_row_list / parse_row: the separators a matrix or a cell row does not need.
static void row_list(LayoutAnalyzer *a, size_t v);

static void rows(LayoutAnalyzer *a) {
    for (size_t vi = 0; vi < a->view.len; vi++) {
        const OctaveLayoutKind k = a->tokens->items[(size_t)(a->view.items[vi])].kind;
        if (k == OCTAVE_LAYOUT_MBra || k == OCTAVE_LAYOUT_CBra) row_list(a, vi + 1);
    }
}
static OctaveLayoutKind view_kind(const LayoutAnalyzer *a, size_t v) {
    return v < a->view.len ? a->tokens->items[(size_t)(a->view.items[v])].kind : OCTAVE_LAYOUT_Newline;
}
static OctaveLayoutLexToken *view_token(LayoutAnalyzer *a, size_t v) {
    return &a->tokens->items[(size_t)(a->view.items[v])];
}
static bool at_end(const LayoutAnalyzer *a, size_t v) { return v >= a->view.len; }
// Skips one element (an expression): up to a top-level , ; NEWLINE or closing bracket.
static size_t skip_element(const LayoutAnalyzer *a, size_t v) {
    int depth = 0;
    for (; v < a->view.len; v++) {
        const OctaveLayoutKind k = view_kind(a, v);
        if (depth == 0 && (k == OCTAVE_LAYOUT_Comma || k == OCTAVE_LAYOUT_Semicolon || k == OCTAVE_LAYOUT_Newline ||
                           is_ket(k) || k == OCTAVE_LAYOUT_AKet))
            break;
        if (k == OCTAVE_LAYOUT_Bra || k == OCTAVE_LAYOUT_MBra || k == OCTAVE_LAYOUT_CBra || k == OCTAVE_LAYOUT_ABra)
            depth++;
        if (is_ket(k) || k == OCTAVE_LAYOUT_AKet) depth--;
    }
    return v;
}
static void row_list(LayoutAnalyzer *a, size_t v) {
    while (!(at_end(a, v) || view_kind(a, v) == OCTAVE_LAYOUT_CKet || view_kind(a, v) == OCTAVE_LAYOUT_MKet)) {
        // parse_row
        bool empty = true;
        if (!(view_kind(a, v) == OCTAVE_LAYOUT_Newline || view_kind(a, v) == OCTAVE_LAYOUT_Semicolon ||
              view_kind(a, v) == OCTAVE_LAYOUT_CKet || view_kind(a, v) == OCTAVE_LAYOUT_MKet)) {
            bool done = false;
            if (view_kind(a, v) == OCTAVE_LAYOUT_Comma) {
                view_token(a, v)->fix.spurious = true;
                v++;
                if (view_kind(a, v) == OCTAVE_LAYOUT_Newline || view_kind(a, v) == OCTAVE_LAYOUT_Semicolon ||
                    view_kind(a, v) == OCTAVE_LAYOUT_Comma || view_kind(a, v) == OCTAVE_LAYOUT_CKet ||
                    view_kind(a, v) == OCTAVE_LAYOUT_MKet)
                    done = true;
            }
            while (!done && !at_end(a, v)) {
                const size_t e = skip_element(a, v);
                if (e == v) break; // not an expression: give up on this bracket
                empty = false;
                size_t ct = e - 1;
                v = e;
                if (view_kind(a, v) == OCTAVE_LAYOUT_Comma) {
                    ct = v;
                    v++;
                }
                if (view_kind(a, v) == OCTAVE_LAYOUT_Newline || view_kind(a, v) == OCTAVE_LAYOUT_Semicolon ||
                    view_kind(a, v) == OCTAVE_LAYOUT_CKet || view_kind(a, v) == OCTAVE_LAYOUT_MKet || at_end(a, v)) {
                    view_token(a, ct)->fix.spurious = true;
                    break;
                }
            }
        }
        // separators
        if (view_kind(a, v) != OCTAVE_LAYOUT_Newline && view_kind(a, v) != OCTAVE_LAYOUT_Semicolon) break;
        const size_t start = v;
        bool first_nl = false;
        size_t first_semi = SIZE_MAX;
        while (!at_end(a, v) &&
               (view_kind(a, v) == OCTAVE_LAYOUT_Newline || view_kind(a, v) == OCTAVE_LAYOUT_Semicolon)) {
            if (view_kind(a, v) == OCTAVE_LAYOUT_Newline)
                first_nl = true;
            else if (first_semi == SIZE_MAX)
                first_semi = v;
            ++v;
        }
        const bool all = first_nl || empty || at_end(a, v) || view_kind(a, v) == OCTAVE_LAYOUT_CKet ||
                         view_kind(a, v) == OCTAVE_LAYOUT_MKet;
        for (size_t s = start; s < v; ++s)
            if (view_kind(a, s) == OCTAVE_LAYOUT_Semicolon && (all || s != first_semi))
                view_token(a, s)->fix.spurious = true;
    }
}

static int layout_index(const LayoutAnalyzer *a, int parser_index) {
    if (parser_index < 0 || (size_t)parser_index >= a->parsed->tokens.len) return -1;
    return a->layout_index[parser_index];
}

static void operators(LayoutAnalyzer *a) {
    for (size_t i = 0; i < a->parsed->nodes.len; ++i) {
        const OctaveAstNode *node = &a->parsed->nodes.items[i];
        const int index = layout_index(a, node->op);
        if (index < 0) continue;
        OctaveLayoutLexToken *token = &a->tokens->items[index];
        if (token->kind != OCTAVE_LAYOUT_Operator) continue;
        if (node->kind == OCTAVE_NODE_Prefix || node->kind == OCTAVE_NODE_Postfix) token->fix.unary = true;
        if (node->kind == OCTAVE_NODE_Postfix)
            token->fix.postfix = true;
        else if (node->kind == OCTAVE_NODE_Binary)
            token->fix.binary = true;
    }
}

static bool is_eos(const LayoutAnalyzer *a, size_t position) {
    if (at_end(a, position)) return false;
    const OctaveLayoutKind kind = view_kind(a, position);
    return kind == OCTAVE_LAYOUT_Semicolon || kind == OCTAVE_LAYOUT_Comma || kind == OCTAVE_LAYOUT_Newline;
}

static void match_eos(LayoutAnalyzer *a, const EosSpec *eos) {
    const int index = layout_index(a, eos->header_end);
    if (index < 0 || a->view_pos[index] < 0) return;
    OctaveLayoutLexToken *ending = &a->tokens->items[index];
    const size_t first = (size_t)a->view_pos[index] + 1;
    size_t last = first;
    bool has_newline = false;
    while (is_eos(a, last)) {
        OctaveLayoutLexToken *token = view_token(a, last++);
        if (token->kind == OCTAVE_LAYOUT_Newline) has_newline = true;
        token->fix.statement_terminator = true;
        token->linked = true;
        token->level = eos->level;
        token->causes = eos->causes;
    }
    if (first == last) {
        if (!at_end(a, last)) {
            ending->fix.flag_continuations = true;
            ending->fix.add_newline = true;
        }
        return;
    }
    OctaveLayoutLexToken *token = view_token(a, first);
    if (eos->semi) {
        if (token->kind == OCTAVE_LAYOUT_Comma) {
            if (a->add_semicolons)
                token->fix.change_to_semicolon = true;
            else
                token->fix.del = true;
        } else if (token->kind != OCTAVE_LAYOUT_Semicolon && a->add_semicolons) {
            ending->fix.add_semicolon_after = true;
        }
        if (!has_newline) {
            if (token->fix.del)
                ending->fix.add_newline = true;
            else
                token->fix.add_newline = true;
        }
    } else if (token->kind != OCTAVE_LAYOUT_Newline) {
        token->fix.del = true;
        if (!has_newline) ending->fix.add_newline = true;
    }
    for (size_t i = first + 1; i < last; ++i) {
        OctaveLayoutLexToken *extra = view_token(a, i);
        if (extra->kind != OCTAVE_LAYOUT_Newline) extra->fix.del = true;
    }
}

static void mark_paren(const LayoutAnalyzer *a, bool *drop, int index) {
    if (index >= 0 && node_at(a, index)->kind == OCTAVE_NODE_Paren) drop[index] = true;
}

// Brackets around brackets and around a whole expression in positions where
// MISS_HIT's parser uses parse_expression.
static void brackets(LayoutAnalyzer *a) {
    bool *drop = xcalloc(a->parsed->nodes.len, sizeof(*drop));
    for (size_t i = 0; i < a->parsed->nodes.len; ++i) {
        const OctaveAstNode *node = &a->parsed->nodes.items[i];
        const OctaveAstChildren kids = node->kids;
        switch (node->kind) {
        case OCTAVE_NODE_Paren:
        case OCTAVE_NODE_ExprStmt:
        case OCTAVE_NODE_IfClause:
        case OCTAVE_NODE_While:
        case OCTAVE_NODE_Switch:
        case OCTAVE_NODE_Case:
            if (kids.len) mark_paren(a, drop, kids.items[0]);
            break;
        case OCTAVE_NODE_Assign:
            if (kids.len > 1 && node_at(a, kids.items[0])->kind == OCTAVE_NODE_Matrix) {
                mark_paren(a, drop, kids.items[1]);
            }
            break;
        case OCTAVE_NODE_For:
            if (kids.len > 1) mark_paren(a, drop, kids.items[1]);
            if (kids.len > 3) mark_paren(a, drop, kids.items[3]);
            break;
        case OCTAVE_NODE_Index:
            for (size_t k = 1; k < kids.len; ++k) mark_paren(a, drop, kids.items[k]);
            break;
        case OCTAVE_NODE_DynField:
            if (kids.len > 1) mark_paren(a, drop, kids.items[1]);
            break;
        default:
            break;
        }
    }
    for (size_t i = 0; i < a->parsed->nodes.len; ++i) {
        if (!drop[i]) continue;
        const OctaveAstNode *node = &a->parsed->nodes.items[i];
        const int open = layout_index(a, node->op >= 0 ? node->op : node->first);
        const int close = layout_index(a, node->last);
        if (open < 0 || close < 0) continue;
        OctaveLayoutLexToken *tokens = a->tokens->items;
        if (tokens[open].kind != OCTAVE_LAYOUT_Bra || tokens[close].kind != OCTAVE_LAYOUT_Ket) continue;
        // Keep brackets that allow an expression to span lines without "...".
        int k = open + 1;
        while (k < close && tokens[k].kind != OCTAVE_LAYOUT_Newline) ++k;
        if (k < close) continue;
        tokens[open].fix.del = true;
        tokens[close].fix.del = true;
    }
    free(drop);
}

void octave_layout_analyze(const OctaveParseResult *parsed, OctaveLayoutLexTokens *tokens, bool add_semicolons) {
    if (parsed->root < 0) return;
    LayoutAnalyzer a = {.parsed = parsed, .tokens = tokens, .add_semicolons = add_semicolons};
    a.links = xcalloc(parsed->tokens.len, sizeof(*a.links));
    a.layout_index = xcalloc(parsed->tokens.len, sizeof(*a.layout_index));
    a.view_pos = xcalloc(tokens->len, sizeof(*a.view_pos));
    for (size_t i = 0; i < parsed->tokens.len; ++i) a.layout_index[i] = -1;

    // The parser's layout view skips trivia and consecutive newlines.
    for (size_t i = 0; i < tokens->len; ++i) {
        const OctaveLayoutLexToken *token = &tokens->items[i];
        if (token->mt >= 0 && a.layout_index[token->mt] < 0) a.layout_index[token->mt] = (int)i;
        a.view_pos[i] = -1;
        if (token->kind == OCTAVE_LAYOUT_Comment || token->kind == OCTAVE_LAYOUT_Continuation || token->continued)
            continue;
        if (token->kind == OCTAVE_LAYOUT_Newline && a.view.len &&
            view_kind(&a, a.view.len - 1) == OCTAVE_LAYOUT_Newline)
            continue;
        a.view_pos[i] = (int)a.view.len;
        array_push(&a.view, (int)i);
    }

    walk(&a, node_at(&a, parsed->root), 0);
    int last_level = 0;
    bool have_link = false;
    for (size_t i = 0; i < tokens->len; ++i) {
        OctaveLayoutLexToken *token = &tokens->items[i];
        if (token->mt >= 0) {
            const TokenLink link = a.links[token->mt];
            token->linked = true;
            token->level = link.level;
            token->causes = link.causes;
            token->fn_end = link.fn_end;
            last_level = token->level;
            have_link = true;
        } else if (token->kind == OCTAVE_LAYOUT_Carray && have_link) {
            token->linked = true;
            token->level = last_level;
        }
    }
    operators(&a);
    for (size_t i = 0; i < a.eos.len; ++i) match_eos(&a, &a.eos.items[i]);
    rows(&a);
    brackets(&a);

    array_free(&a.eos);
    array_free(&a.view);
    free(a.view_pos);
    free(a.layout_index);
    free(a.links);
}
