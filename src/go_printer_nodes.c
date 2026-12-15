// Go printer statement, declaration, and file rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_printer_impl.h"

static void set_comment(GoPrinter *p, GoAstCommentGroup *group) {
    if (!p->failed) go_print_emitter_set_comment(p->emitter, group);
}

static GoPrintPosition position(const GoPrinter *p, GoAstPos pos) {
    GoSourcePosition source = go_print_position(p->emitter, pos);
    return (GoPrintPosition){source.offset, source.line, source.column};
}

static void statement_list(GoPrinter *p, const GoAstNodeArray *list, int indent, bool next_is_rbrace) {
    if (indent > 0) go_print_ast_space(p, GO_PRINT_WS_INDENT);
    int line = 0;
    size_t index = 0;
    GoAstNode *const *items = list->list_.items;
    for (size_t i = 0; i < list->list_.len && !p->failed; ++i) {
        GoAstNode *stmt = items[i];
        if (go_ast_node_kind(stmt) == GO_AST_EmptyStmt) continue;
        if (p->emitter->buffer.text.len) {
            int start = go_print_ast_line(p, go_ast_node_start(stmt));
            go_print_ast_linebreak(p, start, 1, GO_PRINT_WS_IGNORE,
                                   index == 0 || indent == 0 || p->emitter->buffer.out.line > line);
        }
        go_print_record_line(p->emitter, &line);
        go_print_ast_stmt(p, stmt, next_is_rbrace && index == list->list_.len - 1);
        for (GoAstNode *nested = stmt; go_ast_node_kind(nested) == GO_AST_LabeledStmt;) {
            ++line;
            nested = ((GoAstLabeledStmt *)nested)->Stmt;
        }
        ++index;
    }
    if (p->emitter->line_to_record == &line) go_print_record_line(p->emitter, NULL);
    if (indent > 0) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
}

static void block(GoPrinter *p, GoAstBlockStmt *body, int indent) {
    go_print_ast_set_pos(p, body->Lbrace);
    go_print_ast_token(p, GO_TOK_LBRACE);
    statement_list(p, &body->List, indent, true);
    go_print_ast_linebreak(p, go_print_ast_line(p, body->Rbrace), 1, GO_PRINT_WS_IGNORE, true);
    go_print_ast_set_pos(p, body->Rbrace);
    go_print_ast_token(p, GO_TOK_RBRACE);
}

static void control_clause(GoPrinter *p, bool loop, GoAstNode *init, GoAstNode *test, GoAstNode *post) {
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    if (init || post) {
        if (init) go_print_ast_stmt(p, init, false);
        go_print_ast_token(p, GO_TOK_SEMICOLON);
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
    }
    if (test) go_print_ast_expr(p, go_print_strip_parens(test));
    if ((init || post) && loop) {
        go_print_ast_token(p, GO_TOK_SEMICOLON);
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
        if (post) {
            go_print_ast_stmt(p, post, false);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
        }
    } else if (test) {
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
    }
}

static void return_stmt(GoPrinter *p, GoAstReturnStmt *stmt) {
    go_print_ast_token(p, GO_TOK_RETURN);
    if (!stmt->Results.list_.len) return;
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    GoPrintEmitter *emitter = p->emitter;
    bool indent = go_print_indent_list(&stmt->Results, emitter->lines, emitter->line_count, emitter->source_size);
    if (indent) go_print_ast_space(p, GO_PRINT_WS_INDENT);
    go_print_expression_list(p, 0, &stmt->Results, 1, indent ? GO_PRINT_NO_INDENT : 0, 0, false);
    if (indent) go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
}

static void if_stmt(GoPrinter *p, GoAstIfStmt *stmt, bool next_is_rbrace) {
    go_print_ast_token(p, GO_TOK_IF);
    control_clause(p, false, stmt->Init, stmt->Cond, NULL);
    block(p, stmt->Body, 1);
    if (!stmt->Else) return;
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    go_print_ast_token(p, GO_TOK_ELSE);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    GoAstNodeKind next_kind = go_ast_node_kind(stmt->Else);
    if (next_kind == GO_AST_BlockStmt || next_kind == GO_AST_IfStmt) {
        go_print_ast_stmt(p, stmt->Else, next_is_rbrace);
    } else {
        go_print_ast_token(p, GO_TOK_LBRACE);
        go_print_ast_space(p, GO_PRINT_WS_INDENT);
        go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        go_print_ast_stmt(p, stmt->Else, true);
        go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
        go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        go_print_ast_token(p, GO_TOK_RBRACE);
    }
}

static void range_stmt(GoPrinter *p, GoAstRangeStmt *stmt) {
    go_print_ast_token(p, GO_TOK_FOR);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    if (stmt->Key) {
        go_print_ast_expr(p, stmt->Key);
        if (stmt->Value) {
            go_print_ast_set_pos(p, go_ast_node_start(stmt->Value));
            go_print_ast_token(p, GO_TOK_COMMA);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, stmt->Value);
        }
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
        go_print_ast_set_pos(p, stmt->TokPos);
        go_print_ast_token(p, stmt->Tok_);
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
    }
    go_print_ast_token(p, GO_TOK_RANGE);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    go_print_ast_expr(p, go_print_strip_parens(stmt->X));
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    block(p, stmt->Body, 1);
}

static void statement(GoPrinter *p, GoAstNode *node, bool next_is_rbrace) {
    go_print_ast_set_pos(p, go_ast_node_start(node));
    switch (go_ast_node_kind(node)) {
        case GO_AST_BadStmt:
            go_print_ast_text(p, SV_LIT("BadStmt"));
            break;
        case GO_AST_DeclStmt:
            go_print_ast_decl(p, ((GoAstDeclStmt *)node)->Decl);
            break;
        case GO_AST_EmptyStmt:
            break;
        case GO_AST_LabeledStmt: {
            GoAstLabeledStmt *stmt = node;
            go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
            go_print_ast_expr(p, stmt->Label);
            go_print_ast_set_pos(p, stmt->Colon);
            go_print_ast_token(p, GO_TOK_COLON);
            go_print_ast_space(p, GO_PRINT_WS_INDENT);
            GoAstPos start = go_ast_node_start(stmt->Stmt);
            if (go_ast_node_kind(stmt->Stmt) == GO_AST_EmptyStmt) {
                if (!next_is_rbrace) {
                    go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
                    go_print_ast_set_pos(p, start);
                    go_print_ast_token(p, GO_TOK_SEMICOLON);
                    break;
                }
            } else {
                go_print_ast_linebreak(p, go_print_ast_line(p, start), 1, GO_PRINT_WS_IGNORE, true);
            }
            go_print_ast_stmt(p, stmt->Stmt, next_is_rbrace);
            break;
        }
        case GO_AST_ExprStmt:
            go_print_ast_expr(p, ((GoAstExprStmt *)node)->X);
            break;
        case GO_AST_SendStmt: {
            GoAstSendStmt *stmt = node;
            go_print_ast_expr(p, stmt->Chan);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_set_pos(p, stmt->Arrow);
            go_print_ast_token(p, GO_TOK_ARROW);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, stmt->Value);
            break;
        }
        case GO_AST_IncDecStmt: {
            GoAstIncDecStmt *stmt = node;
            go_print_expression(p, stmt->X, GO_LOWEST_PREC, 2);
            go_print_ast_set_pos(p, stmt->TokPos);
            go_print_ast_token(p, stmt->Tok_);
            break;
        }
        case GO_AST_AssignStmt: {
            GoAstAssignStmt *stmt = node;
            int depth = stmt->Lhs.list_.len > 1 && stmt->Rhs.list_.len > 1 ? 2 : 1;
            go_print_expression_list(p, go_ast_node_start(stmt), &stmt->Lhs, depth, 0, stmt->TokPos, false);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_set_pos(p, stmt->TokPos);
            go_print_ast_token(p, stmt->Tok_);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_expression_list(p, stmt->TokPos, &stmt->Rhs, depth, 0, 0, false);
            break;
        }
        case GO_AST_GoStmt:
            go_print_ast_token(p, GO_TOK_GO);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, ((GoAstGoStmt *)node)->Call);
            break;
        case GO_AST_DeferStmt:
            go_print_ast_token(p, GO_TOK_DEFER);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_expr(p, ((GoAstDeferStmt *)node)->Call);
            break;
        case GO_AST_ReturnStmt:
            return_stmt(p, node);
            break;
        case GO_AST_BranchStmt: {
            GoAstBranchStmt *stmt = node;
            go_print_ast_token(p, stmt->Tok_);
            if (stmt->Label) {
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_ast_expr(p, stmt->Label);
            }
            break;
        }
        case GO_AST_BlockStmt:
            block(p, node, 1);
            break;
        case GO_AST_IfStmt:
            if_stmt(p, node, next_is_rbrace);
            break;
        case GO_AST_CaseClause: {
            GoAstCaseClause *stmt = node;
            if (stmt->List.list_.len) {
                go_print_ast_token(p, GO_TOK_CASE);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_expression_list(p, go_ast_node_start(stmt), &stmt->List, 1, 0, stmt->Colon, false);
            } else {
                go_print_ast_token(p, GO_TOK_DEFAULT);
            }
            go_print_ast_set_pos(p, stmt->Colon);
            go_print_ast_token(p, GO_TOK_COLON);
            statement_list(p, &stmt->Body, 1, next_is_rbrace);
            break;
        }
        case GO_AST_SwitchStmt: {
            GoAstSwitchStmt *stmt = node;
            go_print_ast_token(p, GO_TOK_SWITCH);
            control_clause(p, false, stmt->Init, stmt->Tag, NULL);
            block(p, stmt->Body, 0);
            break;
        }
        case GO_AST_TypeSwitchStmt: {
            GoAstTypeSwitchStmt *stmt = node;
            go_print_ast_token(p, GO_TOK_SWITCH);
            if (stmt->Init) {
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_ast_stmt(p, stmt->Init, false);
                go_print_ast_token(p, GO_TOK_SEMICOLON);
            }
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            go_print_ast_stmt(p, stmt->Assign, false);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            block(p, stmt->Body, 0);
            break;
        }
        case GO_AST_CommClause: {
            GoAstCommClause *stmt = node;
            if (stmt->Comm) {
                go_print_ast_token(p, GO_TOK_CASE);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_ast_stmt(p, stmt->Comm, false);
            } else {
                go_print_ast_token(p, GO_TOK_DEFAULT);
            }
            go_print_ast_set_pos(p, stmt->Colon);
            go_print_ast_token(p, GO_TOK_COLON);
            statement_list(p, &stmt->Body, 1, next_is_rbrace);
            break;
        }
        case GO_AST_SelectStmt: {
            GoAstBlockStmt *body = ((GoAstSelectStmt *)node)->Body;
            go_print_ast_token(p, GO_TOK_SELECT);
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            if (!body->List.list_.len && !go_print_emitter_comment_before(p->emitter, position(p, body->Rbrace))) {
                go_print_ast_set_pos(p, body->Lbrace);
                go_print_ast_token(p, GO_TOK_LBRACE);
                go_print_ast_set_pos(p, body->Rbrace);
                go_print_ast_token(p, GO_TOK_RBRACE);
            } else {
                block(p, body, 0);
            }
            break;
        }
        case GO_AST_ForStmt: {
            GoAstForStmt *stmt = node;
            go_print_ast_token(p, GO_TOK_FOR);
            control_clause(p, true, stmt->Init, stmt->Cond, stmt->Post);
            block(p, stmt->Body, 1);
            break;
        }
        case GO_AST_RangeStmt:
            range_stmt(p, node);
            break;
        default:
            break;
    }
}

void go_print_ast_stmt(GoPrinter *p, GoAstNode *node, bool next_is_rbrace) {
    if (p->failed) return;
    if (!go_print_enter(p->emitter)) {
        p->failed = true;
        return;
    }
    statement(p, node, next_is_rbrace);
    go_print_leave(p->emitter);
}

static void value_spec(GoPrinter *p, GoAstValueSpec *spec, bool keep_type) {
    set_comment(p, spec->Doc);
    go_print_ident_list(p, &spec->Names, false);
    int extra_tabs = 3;
    if (spec->Type || keep_type) {
        go_print_ast_space(p, GO_PRINT_WS_VTAB);
        --extra_tabs;
    }
    if (spec->Type) go_print_ast_expr(p, spec->Type);
    if (spec->Values.list_.len) {
        go_print_ast_space(p, GO_PRINT_WS_VTAB);
        go_print_ast_token(p, GO_TOK_ASSIGN);
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
        go_print_expression_list(p, 0, &spec->Values, 1, 0, 0, false);
        --extra_tabs;
    }
    if (spec->Comment) {
        for (; extra_tabs > 0; --extra_tabs) go_print_ast_space(p, GO_PRINT_WS_VTAB);
        set_comment(p, spec->Comment);
    }
}

void go_print_ast_spec(GoPrinter *p, GoAstNode *node, size_t declaration_count, bool indent) {
    switch (go_ast_node_kind(node)) {
        case GO_AST_ImportSpec: {
            GoAstImportSpec *spec = node;
            set_comment(p, spec->Doc);
            if (spec->Name) {
                go_print_ast_expr(p, spec->Name);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            go_print_ast_expr(p, go_print_sanitize_import(&p->emitter->scratch, spec->Path));
            set_comment(p, spec->Comment);
            go_print_ast_set_pos(p, spec->EndPos);
            break;
        }
        case GO_AST_ValueSpec: {
            GoAstValueSpec *spec = node;
            set_comment(p, spec->Doc);
            go_print_ident_list(p, &spec->Names, indent);
            if (spec->Type) {
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_ast_expr(p, spec->Type);
            }
            if (spec->Values.list_.len) {
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_ast_token(p, GO_TOK_ASSIGN);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
                go_print_expression_list(p, 0, &spec->Values, 1, 0, 0, false);
            }
            set_comment(p, spec->Comment);
            break;
        }
        case GO_AST_TypeSpec: {
            GoAstTypeSpec *spec = node;
            set_comment(p, spec->Doc);
            go_print_ast_expr(p, spec->Name);
            if (spec->TypeParams) go_print_parameters(p, spec->TypeParams, GO_PRINT_TYPE_PARAMS);
            go_print_ast_space(p, declaration_count == 1 ? GO_PRINT_WS_BLANK : GO_PRINT_WS_VTAB);
            if (spec->Assign) {
                go_print_ast_token(p, GO_TOK_ASSIGN);
                go_print_ast_space(p, GO_PRINT_WS_BLANK);
            }
            go_print_ast_expr(p, spec->Type);
            set_comment(p, spec->Comment);
            break;
        }
        default:
            break;
    }
}

static void general_decl(GoPrinter *p, GoAstGenDecl *decl) {
    set_comment(p, decl->Doc);
    go_print_ast_set_pos(p, go_ast_node_start(decl));
    go_print_ast_token(p, decl->Tok_);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    size_t count = decl->Specs.list_.len;
    GoAstNode *const *items = decl->Specs.list_.items;
    if (!decl->Lparen && count == 1) {
        go_print_ast_spec(p, items[0], 1, true);
        return;
    }

    go_print_ast_set_pos(p, decl->Lparen);
    go_print_ast_token(p, GO_TOK_LPAREN);
    if (count) {
        go_print_ast_space(p, GO_PRINT_WS_INDENT);
        go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
        bool align = count > 1 && (decl->Tok_ == GO_TOK_CONST || decl->Tok_ == GO_TOK_VAR);
        size_t run_end = 0;
        bool keep_type = false;
        int line = 0;
        for (size_t i = 0; i < count && !p->failed; ++i) {
            GoAstNode *spec = items[i];
            if (align && i == run_end) keep_type = go_print_type_column_run(&decl->Specs, i, &run_end);
            if (i) {
                go_print_ast_linebreak(p, go_print_ast_line(p, go_ast_node_start(spec)), 1, GO_PRINT_WS_IGNORE,
                                       p->emitter->buffer.out.line > line);
            }
            go_print_record_line(p->emitter, &line);
            if (align) value_spec(p, spec, keep_type);
            else go_print_ast_spec(p, spec, count, false);
        }
        if (p->emitter->line_to_record == &line) go_print_record_line(p->emitter, NULL);
        go_print_ast_space(p, GO_PRINT_WS_UNINDENT);
        go_print_ast_space(p, GO_PRINT_WS_FORMFEED);
    }
    go_print_ast_set_pos(p, decl->Rparen);
    go_print_ast_token(p, GO_TOK_RPAREN);
}

static int num_lines(GoPrinter *p, GoAstNode *node) {
    GoAstPos from = go_ast_node_start(node), to = go_ast_node_end(node);
    if (from && to) return go_print_ast_line(p, to) - go_print_ast_line(p, from) + 1;
    return GO_PRINT_INFINITY;
}

int go_print_ast_header_width(GoPrinter *p, GoAstPos start, int column) {
    int line = p->emitter->buffer.pos.line;
    if (start && line > 0 && go_print_ast_line(p, start) == line) return p->emitter->buffer.out.column - column;
    return GO_PRINT_INFINITY;
}

static int body_size(GoPrinter *p, GoAstBlockStmt *body, int max) {
    GoAstPos from = go_ast_node_start(body), to = body->Rbrace;
    if (from && to && go_print_ast_line(p, from) != go_print_ast_line(p, to)) return max + 1;
    size_t count = body->List.list_.len;
    if (count > 5) return max + 1;
    int size = go_print_emitter_comment_size(p->emitter, position(p, to));
    GoAstNode *const *items = body->List.list_.items;
    for (size_t i = 0; i < count && size <= max; ++i) {
        if (i) size += 2;
        int measured;
        if (!go_print_ast_measure(p, items[i], max, &measured)) return max + 1;
        size += measured;
    }
    return size;
}

void go_print_ast_body(GoPrinter *p, int header_size, unsigned char separator, GoAstBlockStmt *body) {
    if (!body || p->failed) return;
    int saved = p->emitter->style.level;
    p->emitter->style.level = 0;
    const int max = 100;
    if (header_size + body_size(p, body, max) <= max) {
        go_print_ast_space(p, separator);
        go_print_ast_set_pos(p, body->Lbrace);
        go_print_ast_token(p, GO_TOK_LBRACE);
        size_t count = body->List.list_.len;
        if (count) {
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
            GoAstNode *const *items = body->List.list_.items;
            for (size_t i = 0; i < count && !p->failed; ++i) {
                if (i) {
                    go_print_ast_token(p, GO_TOK_SEMICOLON);
                    go_print_ast_space(p, GO_PRINT_WS_BLANK);
                }
                go_print_ast_stmt(p, items[i], i + 1 == count);
            }
            go_print_ast_space(p, GO_PRINT_WS_BLANK);
        }
        go_print_ast_mode(p, GO_PRINT_NO_EXTRA_LINEBREAK);
        go_print_ast_set_pos(p, body->Rbrace);
        go_print_ast_token(p, GO_TOK_RBRACE);
        go_print_ast_mode(p, GO_PRINT_NO_EXTRA_LINEBREAK);
    } else if (!p->failed) {
        if (separator != GO_PRINT_WS_IGNORE) go_print_ast_space(p, GO_PRINT_WS_BLANK);
        block(p, body, 1);
    }
    p->emitter->style.level = saved;
}

static void function_decl(GoPrinter *p, GoAstFuncDecl *decl) {
    set_comment(p, decl->Doc);
    GoAstPos start = go_ast_node_start(decl);
    go_print_ast_set_pos(p, start);
    go_print_ast_token(p, GO_TOK_FUNC);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    int column = p->emitter->buffer.out.column - 5;
    if (decl->Recv) {
        go_print_parameters(p, decl->Recv, GO_PRINT_FUNC_PARAMS);
        go_print_ast_space(p, GO_PRINT_WS_BLANK);
    }
    go_print_ast_expr(p, decl->Name);
    go_print_signature(p, decl->Type);
    go_print_ast_body(p, go_print_ast_header_width(p, start, column), GO_PRINT_WS_VTAB, decl->Body);
}

void go_print_ast_decl(GoPrinter *p, GoAstNode *node) {
    if (p->failed) return;
    switch (go_ast_node_kind(node)) {
        case GO_AST_BadDecl:
            go_print_ast_set_pos(p, go_ast_node_start(node));
            go_print_ast_text(p, SV_LIT("BadDecl"));
            break;
        case GO_AST_GenDecl:
            general_decl(p, node);
            break;
        case GO_AST_FuncDecl:
            function_decl(p, node);
            break;
        default:
            break;
    }
}

void go_print_ast_file(GoPrinter *p, GoAstFile *file) {
    set_comment(p, file->Doc);
    go_print_ast_set_pos(p, go_ast_node_start(file));
    go_print_ast_token(p, GO_TOK_PACKAGE);
    go_print_ast_space(p, GO_PRINT_WS_BLANK);
    go_print_ast_expr(p, file->Name);
    GoToken previous = GO_TOK_ILLEGAL;
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len && !p->failed; ++i) {
        GoAstNode *decl = decls[i];
        GoToken token = go_print_decl_token(decl);
        if (p->emitter->buffer.text.len) {
            int min = previous != token || go_print_decl_has_doc(decl) ? 2 : 1;
            go_print_ast_linebreak(p, go_print_ast_line(p, go_ast_node_start(decl)), min, GO_PRINT_WS_IGNORE,
                                   token == GO_TOK_FUNC && num_lines(p, decl) > 1);
        }
        go_print_ast_decl(p, decl);
        previous = token;
    }
    go_print_ast_space(p, GO_PRINT_WS_NEWLINE);
}
