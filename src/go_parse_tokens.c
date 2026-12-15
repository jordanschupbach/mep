// Go parser token expectations and leaf productions. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_parse_cursor.h"

static bool is_literal(GoToken token) {
    return token >= GO_TOK_IDENT && token <= GO_TOK_STRING;
}

static bool at_newline(const GoParseCursor *cursor) {
    return cursor->token == GO_TOK_SEMICOLON && sv_eq(str_view(&cursor->literal), SV_LIT("\n"));
}

static bool record_error(GoParseCursor *cursor, GoAstPos pos, Str *message) {
    bool ok = go_parse_syntax_error(cursor->state, pos, str_view(message));
    str_free(message);
    return ok;
}

bool go_parse_error_expected(GoParseCursor *cursor, GoAstPos pos, StrView expected) {
    Str message = str_from(SV_LIT("expected "));
    str_append(&message, expected);
    if (pos == cursor->pos) {
        if (at_newline(cursor)) {
            str_append(&message, SV_LIT(", found newline"));
        } else if (is_literal(cursor->token)) {
            str_append(&message, SV_LIT(", found "));
            str_append(&message, str_view(&cursor->literal));
        } else {
            str_append(&message, SV_LIT(", found '"));
            str_append_cstr(&message, go_token_string(cursor->token));
            str_push(&message, '\'');
        }
    }
    return record_error(cursor, pos, &message);
}

bool go_parse_expect(GoParseCursor *cursor, GoToken token, bool require_match, GoAstPos *pos) {
    *pos = cursor->pos;
    if (cursor->token != token) {
        Str expected = str_from(SV_LIT("'"));
        str_append_cstr(&expected, go_token_string(token));
        str_push(&expected, '\'');
        bool ok = go_parse_error_expected(cursor, cursor->pos, str_view(&expected));
        str_free(&expected);
        if (!ok) return false;
        if (require_match) *pos = 0;
    }
    go_parse_cursor_next(cursor);
    return true;
}

static bool missing_comma(GoParseCursor *cursor, StrView context) {
    Str message = str_from(SV_LIT("missing ','"));
    if (at_newline(cursor)) str_append(&message, SV_LIT(" before newline"));
    str_append(&message, SV_LIT(" in "));
    str_append(&message, context);
    return record_error(cursor, cursor->pos, &message);
}

bool go_parse_expect_closing(GoParseCursor *cursor, GoToken token, StrView context, GoAstPos *pos) {
    if (cursor->token != token && at_newline(cursor)) {
        if (!missing_comma(cursor, context)) return false;
        go_parse_cursor_next(cursor);
    }
    return go_parse_expect(cursor, token, false, pos);
}

bool go_parse_at_comma(GoParseCursor *cursor, StrView context, GoToken follow, bool *comma) {
    if (cursor->token == GO_TOK_COMMA) {
        *comma = true;
        return true;
    }
    *comma = cursor->token != follow;
    return !*comma || missing_comma(cursor, context);
}

void go_parse_advance(GoParseCursor *cursor, const uint64_t set[2]) {
    while (cursor->token != GO_TOK_EOF_) {
        if (go_parse_sync(cursor->state, cursor->pos, cursor->token, set)) return;
        go_parse_cursor_next(cursor);
    }
}

bool go_parse_expect_semi(GoParseCursor *cursor, const uint64_t sync[2], GoAstCommentGroup **comment) {
    *comment = NULL;
    if (cursor->token == GO_TOK_RPAREN || cursor->token == GO_TOK_RBRACE) return true;
    if (cursor->token != GO_TOK_SEMICOLON && !go_parse_error_expected(cursor, cursor->pos, SV_LIT("';'"))) {
        return false;
    }
    if (cursor->token == GO_TOK_SEMICOLON || cursor->token == GO_TOK_COMMA) {
        bool explicit_semi = sv_eq(str_view(&cursor->literal), SV_LIT(";"));
        if (!explicit_semi) *comment = cursor->line_comment;
        go_parse_cursor_next(cursor);
        if (explicit_semi) *comment = cursor->line_comment;
    } else {
        go_parse_advance(cursor, sync);
    }
    return true;
}

GoAstIdent *go_parse_ident(GoParseCursor *cursor) {
    GoAstPos pos = cursor->pos;
    Str name = {0};
    if (cursor->token == GO_TOK_IDENT) {
        name = str_from(str_view(&cursor->literal));
        go_parse_cursor_next(cursor);
    } else {
        if (!go_parse_expect(cursor, GO_TOK_IDENT, false, &pos)) return NULL;
        name = str_from(SV_LIT("_"));
    }
    GoAstIdent *ident = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_Ident);
    ident->NamePos = pos;
    ident->Name.value_ = name;
    return ident;
}

GoAstBasicLit *go_parse_basic_lit(GoParseCursor *cursor) {
    GoAstBasicLit *lit = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BasicLit);
    lit->ValuePos = cursor->pos;
    lit->ValueEnd = cursor->token == GO_TOK_STRING ? cursor->string_end : cursor->pos + (int)cursor->literal.len;
    lit->Kind = cursor->token;
    str_set(&lit->Value.value_, str_view(&cursor->literal));
    go_parse_cursor_next(cursor);
    return lit;
}

GoAstBranchStmt *go_parse_branch(GoParseCursor *cursor, GoToken token, const uint64_t sync[2]) {
    GoAstPos pos;
    if (!go_parse_expect(cursor, token, false, &pos)) return NULL;
    GoAstIdent *label = NULL;
    if (token == GO_TOK_GOTO ||
        ((token == GO_TOK_CONTINUE || token == GO_TOK_BREAK) && cursor->token == GO_TOK_IDENT)) {
        label = go_parse_ident(cursor);
        if (!label) return NULL;
    }
    GoAstCommentGroup *comment;
    if (!go_parse_expect_semi(cursor, sync, &comment)) return NULL;
    GoAstBranchStmt *stmt = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BranchStmt);
    stmt->TokPos = pos;
    stmt->Tok_ = token;
    stmt->Label = label;
    return stmt;
}

GoAstImportSpec *go_parse_import_spec(GoParseCursor *cursor, GoAstCommentGroup *doc,
                                     const uint64_t stmt_start[2], const uint64_t expr_end[2]) {
    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstIdent *name = NULL;
    if (cursor->token == GO_TOK_IDENT) {
        name = go_parse_ident(cursor);
    } else if (cursor->token == GO_TOK_PERIOD) {
        name = go_ast_new_node(nodes, GO_AST_Ident);
        name->NamePos = cursor->pos;
        str_set(&name->Name.value_, SV_LIT("."));
        go_parse_cursor_next(cursor);
    }

    GoAstPos pos = cursor->pos, end = pos;
    Str path = {0};
    if (cursor->token == GO_TOK_STRING) {
        path = str_from(str_view(&cursor->literal));
        end = cursor->string_end;
        go_parse_cursor_next(cursor);
    } else if (is_literal(cursor->token)) {
        if (!go_parse_syntax_error(cursor->state, pos, SV_LIT("import path must be a string"))) return NULL;
        go_parse_cursor_next(cursor);
    } else {
        if (!go_parse_syntax_error(cursor->state, pos, SV_LIT("missing import path"))) return NULL;
        go_parse_advance(cursor, expr_end);
    }
    GoAstCommentGroup *comment;
    if (!go_parse_expect_semi(cursor, stmt_start, &comment)) {
        str_free(&path);
        return NULL;
    }

    GoAstImportSpec *spec = go_ast_new_node(nodes, GO_AST_ImportSpec);
    GoAstBasicLit *literal = go_ast_new_node(nodes, GO_AST_BasicLit);
    literal->ValuePos = pos;
    literal->ValueEnd = end;
    literal->Kind = GO_TOK_STRING;
    literal->Value.value_ = path;
    spec->Doc = doc;
    spec->Name = name;
    spec->Path = literal;
    spec->Comment = comment;
    return spec;
}
