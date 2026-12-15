// Go printer expression rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_printer_impl.h"

#include <math.h>

void go_print_ast_token(GoPrinter *p, GoToken tok) {
    if (!p->failed) go_print_item_token(p->emitter, tok);
}

void go_print_ast_space(GoPrinter *p, unsigned char ws) {
    if (!p->failed) go_print_item_space(p->emitter, ws);
}

void go_print_ast_mode(GoPrinter *p, int flags) {
    if (!p->failed) go_print_item_mode(p->emitter, flags);
}

void go_print_ast_text(GoPrinter *p, StrView value) {
    if (!p->failed) go_print_item_text(p->emitter, value);
}

void go_print_ast_set_pos(GoPrinter *p, GoAstPos pos) {
    go_print_set_pos(p->emitter, pos);
}

int go_print_ast_line(const GoPrinter *p, GoAstPos pos) {
    return go_print_position(p->emitter, pos).line;
}

int go_print_ast_linebreak(GoPrinter *p, int line, int min, unsigned char ws, bool section) {
    return p->failed ? 0 : go_print_linebreak(p->emitter, line, min, ws, section);
}

static void expr0(GoPrinter *p, GoAstNode *node, int depth) {
    go_print_expression(p, node, GO_LOWEST_PREC, depth);
}

void go_print_ast_expr(GoPrinter *p, GoAstNode *node) {
    expr0(p, node, 1);
}

static int reduced_depth(int depth) {
    --depth;
    return depth < 1 ? 1 : depth;
}

void go_print_expression_list(GoPrinter *p, GoAstPos previous, const GoAstNodeArray *list,
                              int depth, unsigned flags, GoAstPos following, bool incomplete) {
    size_t len = list->list_.len;
    GoAstNode *const *items = list->list_.items;
    GoSourcePosition prev = go_print_position(p->emitter, previous);
    GoSourcePosition next = go_print_position(p->emitter, following);
    if (p->failed) return;
    if (!len) {
        if (incomplete && prev.line > 0 && prev.line == next.line) {
            go_print_ast_text(p, SV_LIT("/* contains filtered or unexported fields */"));
        } else if (incomplete) {
            go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
            go_print_ast_space(p, GO_PRINT_WS_INDENT);
            go_print_ast_text(p, SV_LIT("// contains filtered or unexported fields"));
            go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
            go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
        }
        return;
    }

    int line = go_print_ast_line(p, go_ast_node_start(items[0]));
    if (prev.line > 0 && prev.line == line && line == go_print_ast_line(p, go_ast_node_end(items[len - 1]))) {
        for (size_t i = 0; i < len && !p->failed; ++i) {
            if (i) {
                go_print_ast_set_pos(p, go_ast_node_start(items[i]));
                go_print_ast_token(p, GO_TOK_COMMA);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            expr0(p, items[i], depth);
        }
        if (incomplete) {
            go_print_ast_token(p, GO_TOK_COMMA);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_text(p, SV_LIT("/* contains filtered or unexported fields */"));
        }
        return;
    }

    unsigned char ws = flags & GO_PRINT_NO_INDENT ? GO_PRINT_WS_IGNORE : GO_PRINT_WS_INDENT;
    size_t after_break = 0;
    if (prev.line > 0 && prev.line < line && go_print_ast_linebreak(p, line, 0, ws, true) > 0) {
        ws = GO_PRINT_WS_IGNORE;
        after_break = 1;
    }
    int size = 0;
    double log_sum = 0;
    int count = 0;
    int prev_line = prev.line;
    for (size_t i = 0; i < len && !p->failed; ++i) {
        GoAstNode *node = items[i];
        GoAstPos start = go_ast_node_start(node);
        line = go_print_ast_line(p, start);
        bool use_formfeed = true;
        int prev_size = size;
        const int max = 1000000;
        if (!go_print_ast_measure(p, node, max, &size)) return;
        GoAstKeyValueExpr *pair = go_ast_node_kind(node) == GO_AST_KeyValueExpr ? node : NULL;
        if (size <= max && prev.line > 0 && next.line > 0) {
            if (pair && !go_print_ast_measure(p, pair->Key, max, &size)) return;
        } else {
            size = 0;
        }
        if (prev_size > 0 && size > 0) {
            if (!count || (prev_size <= 40 && size <= 40)) {
                use_formfeed = false;
            } else {
                double ratio = (double)size / exp(log_sum / (double)count);
                use_formfeed = 2.5 * ratio <= 1 || 2.5 <= ratio;
            }
        }
        bool needs_linebreak = prev_line > 0 && prev_line < line;
        if (i) {
            if (!needs_linebreak) go_print_ast_set_pos(p, start);
            go_print_ast_token(p, GO_TOK_COMMA);
            bool needs_blank = true;
            if (needs_linebreak) {
                int breaks = go_print_ast_linebreak(p, line, 0, ws, use_formfeed || after_break < i);
                if (breaks > 0) {
                    ws = GO_PRINT_WS_IGNORE;
                    after_break = i + 1;
                    needs_blank = false;
                }
                if (breaks > 1) {
                    log_sum = 0;
                    count = 0;
                }
            }
            if (needs_blank) go_print_ast_space(p, GO_PRINT_WS_BLANK);
        }
        if (len > 1 && pair && size > 0 && needs_linebreak) {
            go_print_ast_expr(p, pair->Key);
            go_print_ast_set_pos(p, pair->Colon);
            go_print_ast_token(p, GO_TOK_COLON);
            go_print_ast_space(p, GO_PRINT_WS_VTAB);
            go_print_ast_expr(p, pair->Value);
        } else {
            expr0(p, node, depth);
        }
        if (size > 0) {
            log_sum += log((double)size);
            ++count;
        }
        prev_line = line;
    }

    bool unindent = ws == GO_PRINT_WS_IGNORE && !(flags & GO_PRINT_NO_INDENT);
    if ((flags & GO_PRINT_COMMA_TERM) && next.line > 0 && p->emitter->buffer.pos.line < next.line) {
        go_print_ast_token(p, GO_TOK_COMMA);
        if (incomplete) {
            go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
            go_print_ast_text(p, SV_LIT("// contains filtered or unexported fields"));
        }
        if (unindent) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
        go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        return;
    }
    if (incomplete) {
        go_print_ast_token(p, GO_TOK_COMMA);
        go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
        go_print_ast_text(p, SV_LIT("// contains filtered or unexported fields"));
        go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
    }
    if (unindent) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
}

static void binary_expr(GoPrinter *p, GoAstBinaryExpr *x, int min, int depth) {
    int prec = go_token_precedence(x->Op);
    if (prec < min) {
        go_print_ast_token(p, GO_TOK_LPAREN);
        expr0(p, x, reduced_depth(depth));
        go_print_ast_token(p, GO_TOK_RPAREN);
        return;
    }
    bool print_blank = prec < go_print_binary_cutoff(x, depth);
    go_print_expression(p, x->X, prec, depth + go_print_precedence_delta(x->X, prec));
    if (print_blank) go_print_ast_space(p, GO_PRINT_WS_BLANK);
    int xline = p->emitter->buffer.pos.line;
    int yline = go_print_ast_line(p, go_ast_node_start(x->Y));
    go_print_ast_set_pos(p, x->OpPos);
    go_print_ast_token(p, x->Op);
    bool indented = xline != yline && xline > 0 && yline > 0 &&
        go_print_ast_linebreak(p, yline, 1, GO_PRINT_WS_INDENT, true) > 0;
    if (print_blank && !indented) go_print_ast_space(p, GO_PRINT_WS_BLANK);
    go_print_expression(p, x->Y, prec + 1, depth + 1);
    if (indented) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
}

static bool selector(GoPrinter *p, GoAstSelectorExpr *x, int depth, bool method) {
    go_print_expression(p, x->X, GO_HIGHEST_PREC, depth);
    go_print_ast_token(p, GO_TOK_PERIOD);
    GoAstPos start = go_ast_node_start(x->Sel);
    int line = p->emitter->buffer.pos.line;
    bool indent = line > 0 && line < go_print_ast_line(p, start);
    if (indent) {
        go_print_ast_space(p, GO_PRINT_WS_INDENT);
        go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
    }
    go_print_ast_set_pos(p, start);
    if (!p->failed) go_print_item_ident(p->emitter, x->Sel);
    if (indent && !method) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
    return indent;
}

static void call_expr(GoPrinter *p, GoAstCallExpr *x, int depth) {
    if (x->Args.list_.len > 1) ++depth;
    GoAstNodeKind kind = go_ast_node_kind(x->Fun);
    bool parens = kind == GO_AST_FuncType ||
        (kind == GO_AST_ChanType && ((GoAstChanType *)x->Fun)->Dir == GO_AST_RECV);
    if (parens) go_print_ast_token(p, GO_TOK_LPAREN);
    bool indented = false;
    if (kind == GO_AST_SelectorExpr) indented = selector(p, x->Fun, depth, true);
    else go_print_expression(p, x->Fun, GO_HIGHEST_PREC, depth);
    if (parens) go_print_ast_token(p, GO_TOK_RPAREN);
    go_print_ast_set_pos(p, x->Lparen);
    go_print_ast_token(p, GO_TOK_LPAREN);
    if (x->Ellipsis) {
        go_print_expression_list(p, x->Lparen, &x->Args, depth, 0, x->Ellipsis, false);
        go_print_ast_set_pos(p, x->Ellipsis);
        go_print_ast_token(p, GO_TOK_ELLIPSIS);
        if (x->Rparen && go_print_ast_line(p, x->Ellipsis) < go_print_ast_line(p, x->Rparen)) {
            go_print_ast_token(p, GO_TOK_COMMA);
            go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        }
    } else {
        go_print_expression_list(p, x->Lparen, &x->Args, depth, GO_PRINT_COMMA_TERM, x->Rparen, false);
    }
    go_print_ast_set_pos(p, x->Rparen);
    go_print_ast_token(p, GO_TOK_RPAREN);
    if (indented) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
}

static void slice_expr(GoPrinter *p, GoAstSliceExpr *x, int depth) {
    go_print_expression(p, x->X, GO_HIGHEST_PREC, 1);
    go_print_ast_set_pos(p, x->Lbrack);
    go_print_ast_token(p, GO_TOK_LBRACK);

    GoAstNode *indices[] = {x->Low, x->High, x->Max};
    size_t count = x->Max ? 3 : 2;
    bool blanks = false;
    if (depth <= 1) {
        int index_count = 0;
        bool binary = false;
        for (size_t i = 0; i < count; ++i) {
            if (indices[i]) ++index_count;
            if (go_ast_node_kind(indices[i]) == GO_AST_BinaryExpr) binary = true;
        }
        blanks = index_count > 1 && binary;
    }
    for (size_t i = 0; i < count; ++i) {
        if (i) {
            if (indices[i - 1] && blanks) go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_token(p, GO_TOK_COLON);
            if (indices[i] && blanks) go_print_ast_space(p, GO_PRINT_WS_BLANK);
        }
        if (indices[i]) expr0(p, indices[i], depth + 1);
    }
    go_print_ast_set_pos(p, x->Rbrack);
    go_print_ast_token(p, GO_TOK_RBRACK);
}

static void func_lit(GoPrinter *p, GoAstFuncLit *x) {
    GoAstPos start = go_ast_node_start(x->Type);
    go_print_ast_set_pos(p, start);
    go_print_ast_token(p, GO_TOK_FUNC);
    int column = p->emitter->buffer.out.column - 4;
    go_print_signature(p, x->Type);
    if (p->failed) return;
    int header = go_print_ast_header_width(p, start, column);
    go_print_ast_body(p, header, GO_PRINT_WS_BLANK, x->Body);
}

static void composite_lit(GoPrinter *p, GoAstCompositeLit *x, int depth) {
    if (x->Type) go_print_expression(p, x->Type, GO_HIGHEST_PREC, depth);
    ++p->emitter->style.level;
    go_print_ast_set_pos(p, x->Lbrace);
    go_print_ast_token(p, GO_TOK_LBRACE);
    go_print_expression_list(p, x->Lbrace, &x->Elts, 1, GO_PRINT_COMMA_TERM, x->Rbrace, x->Incomplete);
    int flags = GO_PRINT_NO_EXTRA_LINEBREAK;
    if (x->Elts.list_.len) flags |= GO_PRINT_NO_EXTRA_BLANK;
    go_print_ast_space(p, GO_PRINT_WS_INDENT);
    go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
    go_print_ast_mode(p, flags);
    go_print_ast_set_pos(p, x->Rbrace);
    go_print_ast_token(p, GO_TOK_RBRACE);
    go_print_ast_mode(p, flags);
    --p->emitter->style.level;
}

static void expression(GoPrinter *p, GoAstNode *node, int prec, int depth) {
    go_print_ast_set_pos(p, go_ast_node_start(node));
    switch (go_ast_node_kind(node)) {
        case GO_AST_BadExpr:
            go_print_ast_text(p, SV_LIT("BadExpr"));
            break;
        case GO_AST_Ident:
            go_print_item_ident(p->emitter, node);
            break;
        case GO_AST_BinaryExpr:
            binary_expr(p, node, prec, depth < 1 ? 1 : depth);
            break;
        case GO_AST_KeyValueExpr: {
            GoAstKeyValueExpr *x = node;
            go_print_ast_expr(p, x->Key);
            go_print_ast_set_pos(p, x->Colon);
            go_print_ast_token(p, GO_TOK_COLON);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, x->Value);
            break;
        }
        case GO_AST_StarExpr: {
            GoAstStarExpr *x = node;
            if (GO_UNARY_PREC < prec) go_print_ast_token(p, GO_TOK_LPAREN);
            go_print_ast_token(p, GO_TOK_MUL);
            go_print_ast_expr(p, x->X);
            if (GO_UNARY_PREC < prec) go_print_ast_token(p, GO_TOK_RPAREN);
            break;
        }
        case GO_AST_UnaryExpr: {
            GoAstUnaryExpr *x = node;
            if (GO_UNARY_PREC < prec) {
                go_print_ast_token(p, GO_TOK_LPAREN);
                go_print_ast_expr(p, x);
                go_print_ast_token(p, GO_TOK_RPAREN);
            } else {
                go_print_ast_token(p, x->Op);
                if (x->Op == GO_TOK_RANGE) go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_expression(p, x->X, GO_UNARY_PREC, depth);
            }
            break;
        }
        case GO_AST_BasicLit:
            go_print_item_literal(p->emitter, node, true);
            break;
        case GO_AST_FuncLit:
            func_lit(p, node);
            break;
        case GO_AST_ParenExpr: {
            GoAstParenExpr *x = node;
            if (go_ast_node_kind(x->X) == GO_AST_ParenExpr) {
                expr0(p, x->X, depth);
            } else {
                go_print_ast_token(p, GO_TOK_LPAREN);
                expr0(p, x->X, reduced_depth(depth));
                go_print_ast_set_pos(p, x->Rparen);
                go_print_ast_token(p, GO_TOK_RPAREN);
            }
            break;
        }
        case GO_AST_SelectorExpr:
            selector(p, node, depth, false);
            break;
        case GO_AST_TypeAssertExpr: {
            GoAstTypeAssertExpr *x = node;
            go_print_expression(p, x->X, GO_HIGHEST_PREC, depth);
            go_print_ast_token(p, GO_TOK_PERIOD);
            go_print_ast_set_pos(p, x->Lparen);
            go_print_ast_token(p, GO_TOK_LPAREN);
            if (x->Type) go_print_ast_expr(p, x->Type);
            else go_print_ast_token(p, GO_TOK_TYPE);
            go_print_ast_set_pos(p, x->Rparen);
            go_print_ast_token(p, GO_TOK_RPAREN);
            break;
        }
        case GO_AST_IndexExpr: {
            GoAstIndexExpr *x = node;
            go_print_expression(p, x->X, GO_HIGHEST_PREC, 1);
            go_print_ast_set_pos(p, x->Lbrack);
            go_print_ast_token(p, GO_TOK_LBRACK);
            expr0(p, x->Index, depth + 1);
            go_print_ast_set_pos(p, x->Rbrack);
            go_print_ast_token(p, GO_TOK_RBRACK);
            break;
        }
        case GO_AST_IndexListExpr: {
            GoAstIndexListExpr *x = node;
            go_print_expression(p, x->X, GO_HIGHEST_PREC, 1);
            go_print_ast_set_pos(p, x->Lbrack);
            go_print_ast_token(p, GO_TOK_LBRACK);
            go_print_expression_list(p, x->Lbrack, &x->Indices, depth + 1, GO_PRINT_COMMA_TERM, x->Rbrack, false);
            go_print_ast_set_pos(p, x->Rbrack);
            go_print_ast_token(p, GO_TOK_RBRACK);
            break;
        }
        case GO_AST_SliceExpr:
            slice_expr(p, node, depth);
            break;
        case GO_AST_CallExpr:
            call_expr(p, node, depth);
            break;
        case GO_AST_CompositeLit:
            composite_lit(p, node, depth);
            break;
        case GO_AST_Ellipsis: {
            GoAstEllipsis *x = node;
            go_print_ast_token(p, GO_TOK_ELLIPSIS);
            if (x->Elt) go_print_ast_expr(p, x->Elt);
            break;
        }
        case GO_AST_ArrayType: {
            GoAstArrayType *x = node;
            go_print_ast_token(p, GO_TOK_LBRACK);
            if (x->Len) go_print_ast_expr(p, x->Len);
            go_print_ast_token(p, GO_TOK_RBRACK);
            go_print_ast_expr(p, x->Elt);
            break;
        }
        case GO_AST_StructType: {
            GoAstStructType *x = node;
            go_print_ast_token(p, GO_TOK_STRUCT);
            go_print_fields(p, x->Fields, true, x->Incomplete);
            break;
        }
        case GO_AST_FuncType:
            go_print_ast_token(p, GO_TOK_FUNC);
            go_print_signature(p, node);
            break;
        case GO_AST_InterfaceType: {
            GoAstInterfaceType *x = node;
            go_print_ast_token(p, GO_TOK_INTERFACE);
            go_print_fields(p, x->Methods, false, x->Incomplete);
            break;
        }
        case GO_AST_MapType: {
            GoAstMapType *x = node;
            go_print_ast_token(p, GO_TOK_MAP);
            go_print_ast_token(p, GO_TOK_LBRACK);
            go_print_ast_expr(p, x->Key);
            go_print_ast_token(p, GO_TOK_RBRACK);
            go_print_ast_expr(p, x->Value);
            break;
        }
        case GO_AST_ChanType: {
            GoAstChanType *x = node;
            switch (x->Dir) {
                case GO_AST_SEND | GO_AST_RECV:
                    go_print_ast_token(p, GO_TOK_CHAN);
                    break;
                case GO_AST_RECV:
                    go_print_ast_token(p, GO_TOK_ARROW);
                    go_print_ast_token(p, GO_TOK_CHAN);
                    break;
                case GO_AST_SEND:
                    go_print_ast_token(p, GO_TOK_CHAN);
                    go_print_ast_set_pos(p, x->Arrow);
                    go_print_ast_token(p, GO_TOK_ARROW);
                    break;
                default:
                    break;
            }
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, x->Value);
            break;
        }
        default:
            break;
    }
}

void go_print_expression(GoPrinter *p, GoAstNode *node, int precedence, int depth) {
    if (p->failed) return;
    if (!go_print_enter(p->emitter)) {
        p->failed = true;
        return;
    }
    expression(p, node, precedence, depth);
    go_print_leave(p->emitter);
}

void go_print_ident_list(GoPrinter *p, const GoAstIdentArray *list, bool indent) {
    GoAstNodeArray nodes = {0};
    GoAstIdent *const *names = list->list_.items;
    go_ast_list_reserve(&nodes.list_, list->list_.len, sizeof(GoAstNode *));
    for (size_t i = 0; i < list->list_.len; ++i) {
        GoAstNode *name = names[i];
        go_ast_list_push(&nodes.list_, &name, sizeof(name));
    }
    go_print_expression_list(p, 0, &nodes, 1, indent ? 0 : GO_PRINT_NO_INDENT, 0, false);
    go_ast_list_free(&nodes.list_);
}

static GoAstNode *without_parens(GoAstNode *node) {
    while (go_ast_node_kind(node) == GO_AST_ParenExpr) node = ((GoAstParenExpr *)node)->X;
    return node;
}

void go_print_parameters(GoPrinter *p, GoAstFieldList *fields, GoPrintParameterMode kind) {
    bool ordinary = kind == GO_PRINT_FUNC_PARAMS;
    go_print_ast_set_pos(p, fields->Opening);
    go_print_ast_token(p, ordinary ? GO_TOK_LPAREN : GO_TOK_LBRACK);
    size_t count = fields->List.list_.len;
    GoAstField *const *items = fields->List.list_.items;
    if (count) {
        int prev_line = go_print_ast_line(p, fields->Opening);
        unsigned char ws = GO_PRINT_WS_INDENT;
        for (size_t i = 0; i < count && !p->failed; ++i) {
            GoAstField *field = items[i];
            GoAstPos start = go_ast_node_start(field);
            int begin = go_print_ast_line(p, start);
            int end = go_print_ast_line(p, go_ast_node_end(field));
            bool needs_linebreak = prev_line > 0 && prev_line < begin;
            if (i) {
                if (!needs_linebreak) go_print_ast_set_pos(p, start);
                go_print_ast_token(p, GO_TOK_COMMA);
            }
            if (needs_linebreak && go_print_ast_linebreak(p, begin, 0, ws, true) > 0) {
                ws = GO_PRINT_WS_IGNORE;
            } else if (i) {
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            if (field->Names.list_.len) {
                go_print_ident_list(p, &field->Names, ws == GO_PRINT_WS_INDENT);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            go_print_ast_expr(p, without_parens(field->Type));
            prev_line = end;
        }
        int closing = go_print_ast_line(p, fields->Closing);
        if (prev_line > 0 && prev_line < closing) {
            go_print_ast_token(p, GO_TOK_COMMA);
            go_print_ast_linebreak(p, closing, 0, GO_PRINT_WS_IGNORE, true);
        } else if (kind == GO_PRINT_TYPE_PARAMS && go_ast_num_fields(fields) == 1 &&
                   go_print_combines_with_name(without_parens(items[0]->Type))) {
            go_print_ast_token(p, GO_TOK_COMMA);
        }
        if (ws == GO_PRINT_WS_IGNORE) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
    }
    go_print_ast_set_pos(p, fields->Closing);
    go_print_ast_token(p, ordinary ? GO_TOK_RPAREN : GO_TOK_RBRACK);
}

void go_print_signature(GoPrinter *p, GoAstFuncType *type) {
    if (type->TypeParams) go_print_parameters(p, type->TypeParams, GO_PRINT_FUNC_TYPE_PARAMS);
    if (type->Params) {
        go_print_parameters(p, type->Params, GO_PRINT_FUNC_PARAMS);
    } else {
        go_print_ast_token(p, GO_TOK_LPAREN);
        go_print_ast_token(p, GO_TOK_RPAREN);
    }
    GoAstFieldList *results = type->Results;
    int count = go_ast_num_fields(results);
    if (count > 0) {
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
        GoAstField *first = ((GoAstField *const *)results->List.list_.items)[0];
        if (count == 1 && !first->Names.list_.len) go_print_ast_expr(p, without_parens(first->Type));
        else go_print_parameters(p, results, GO_PRINT_FUNC_PARAMS);
    }
}

static bool compact_field(GoPrinter *p, GoAstField *field) {
    if (field->Tag || field->Comment) return false;
    const int max = 30;
    int width = 0;
    GoAstIdent *const *names = field->Names.list_.items;
    for (size_t i = 0; i < field->Names.list_.len; ++i) {
        if (i) width += 2;
        width += (int)utf8_count(str_view(&names[i]->Name.value_));
        if (width >= max) break;
    }
    int type_size;
    if (!go_print_ast_measure(p, field->Type, max, &type_size)) return false;
    return (width > 0 ? 1 : 0) + type_size <= max;
}

static void method(GoPrinter *p, GoAstField *field) {
    if (field->Names.list_.len) {
        GoAstIdent *const *names = field->Names.list_.items;
        go_print_ast_expr(p, names[0]);
        go_print_signature(p, field->Type);
    } else {
        go_print_ast_expr(p, field->Type);
    }
}

static void compact_field_body(GoPrinter *p, GoAstField *field, bool structure) {
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    if (structure) {
        GoAstIdent *const *names = field->Names.list_.items;
        for (size_t i = 0; i < field->Names.list_.len; ++i) {
            if (i) {
                go_print_ast_token(p, GO_TOK_COMMA);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            go_print_ast_expr(p, names[i]);
        }
        if (field->Names.list_.len) go_print_ast_space(p, GO_PRINT_WS_BLANK);
        go_print_ast_expr(p, field->Type);
    } else {
        method(p, field);
    }
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
}

static void struct_field(GoPrinter *p, GoAstField *field, unsigned char separator) {
    bool named = field->Names.list_.len != 0;
    int extra_tabs = named ? 1 : 2;
    if (named) {
        go_print_ident_list(p, &field->Names, false);
        go_print_ast_space(p, separator);
    }
    go_print_ast_expr(p, field->Type);
    if (field->Tag) {
        if (named && separator == GO_PRINT_WS_VTAB) go_print_ast_space(p, separator);
        go_print_ast_space(p, separator);
        go_print_ast_expr(p, field->Tag);
        extra_tabs = 0;
    }
    if (field->Comment && !p->failed) {
        for (; extra_tabs > 0; --extra_tabs) go_print_ast_space(p, separator);
        go_print_emitter_set_comment(p->emitter, field->Comment);
    }
}

static void noncompact_fields(GoPrinter *p, GoAstFieldList *fields, bool structure, bool incomplete) {
    size_t count = fields->List.list_.len;
    GoAstField *const *items = fields->List.list_.items;
    unsigned char separator = count == 1 ? GO_PRINT_WS_BLANK : GO_PRINT_WS_VTAB;
    int line = 0;
    for (size_t i = 0; i < count && !p->failed; ++i) {
        GoAstField *field = items[i];
        if (i) {
            go_print_ast_linebreak(p, go_print_ast_line(p, go_ast_node_start(field)), 1, GO_PRINT_WS_IGNORE, p->emitter->buffer.out.line > line);
        }
        go_print_emitter_set_comment(p->emitter, field->Doc);
        go_print_record_line(p->emitter, &line);
        if (structure) {
            struct_field(p, field, separator);
        } else {
            method(p, field);
            if (!p->failed) go_print_emitter_set_comment(p->emitter, field->Comment);
        }
    }
    if (incomplete && !p->failed) {
        if (count) go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        GoSourcePosition closing = go_print_position(p->emitter, fields->Closing);
        GoPrintPosition pos = {closing.offset, closing.line, closing.column};
        go_print_emitter_flush(p->emitter, pos, GO_TOK_RBRACE);
        go_print_emitter_line_comment(p->emitter, structure ? SV_LIT("// contains filtered or unexported fields") :
                                                            SV_LIT("// contains filtered or unexported methods"));
    }
    if (p->emitter->line_to_record == &line) go_print_record_line(p->emitter, NULL);
}

void go_print_fields(GoPrinter *p, GoAstFieldList *fields, bool structure, bool incomplete) {
    GoSourcePosition closing = go_print_position(p->emitter, fields->Closing);
    GoPrintPosition next = {closing.offset, closing.line, closing.column};
    bool comments = incomplete || go_print_emitter_comment_before(p->emitter, next);
    bool one_line = fields->Opening && fields->Closing && go_print_ast_line(p, fields->Opening) == closing.line;
    size_t count = fields->List.list_.len;
    GoAstField *const *items = fields->List.list_.items;
    if (!comments && one_line && (!count || (count == 1 && compact_field(p, items[0])))) {
        go_print_ast_set_pos(p, fields->Opening);
        go_print_ast_token(p, GO_TOK_LBRACE);
        if (count) compact_field_body(p, items[0], structure);
        go_print_ast_set_pos(p, fields->Closing);
        go_print_ast_token(p, GO_TOK_RBRACE);
        return;
    }
    if (p->failed) return;
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    go_print_ast_set_pos(p, fields->Opening);
    go_print_ast_token(p, GO_TOK_LBRACE);
    go_print_ast_space(p, GO_PRINT_WS_INDENT);
    if (comments || count) go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
    noncompact_fields(p, fields, structure, incomplete);
    go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
    go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
    go_print_ast_set_pos(p, fields->Closing);
    go_print_ast_token(p, GO_TOK_RBRACE);
}
