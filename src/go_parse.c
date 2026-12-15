// mep's Go parser: see go_parse.h. A translation, function for function,
// of Go 1.26's go/parser (parser.go) using go_scan.c, so the
// errors and the tree match go/parser in ParseComments|SkipObjectResolution
// mode (what gofmt uses). Left out: tracing, the object resolver,
// //go:build version extraction, and //line directives' effect on reported
// positions (their malformed-number errors are kept); positions here are
// always the physical ones.
//
// The Go source this is translated from carries this notice:
//
// Copyright 2009 The Go Authors.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//    * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//    * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//    * Neither the name of Google LLC nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "go_parse.h"

#include "go_parse_expr.h"

#define COUNT_OF(array) (sizeof(array) / sizeof((array)[0]))

static void token_set(uint64_t set[2], const GoToken *tokens, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        GoToken token = tokens[i];
        set[token / 64] |= UINT64_C(1) << (token % 64);
    }
}

static bool ident_list(GoParseCursor *cursor, GoAstIdentArray *names) {
    for (;;) {
        GoAstIdent *name = go_parse_ident(cursor);
        if (!name) return false;
        go_ast_list_push(&names->list_, &name, sizeof(name));
        if (cursor->token != GO_TOK_COMMA) return true;
        go_parse_cursor_next(cursor);
    }
}

static GoAstNode *value_spec(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstCommentGroup *doc,
                             GoToken keyword) {
    GoAstNodeArray values = {0};
    GoAstIdentArray names = {0};
    GoAstNode *type = NULL;
    GoAstCommentGroup *comment;
    if (!ident_list(cursor, &names)) goto fail;
    if (keyword == GO_TOK_CONST) {
        if (cursor->token != GO_TOK_EOF_ && cursor->token != GO_TOK_SEMICOLON && cursor->token != GO_TOK_RPAREN &&
            !go_parse_try_type(cursor, rules, &type)) goto fail;
    } else if (cursor->token != GO_TOK_ASSIGN) {
        type = go_parse_type(cursor, rules);
        if (!type) goto fail;
    }
    if (cursor->token == GO_TOK_ASSIGN) {
        go_parse_cursor_next(cursor);
        if (!go_parse_expr_list(cursor, rules, true, &values)) goto fail;
    }
    if (!go_parse_expect_semi(cursor, rules->stmt_start, &comment)) goto fail;

    GoAstValueSpec *spec = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_ValueSpec);
    spec->Doc = doc;
    spec->Names = names;
    spec->Type = type;
    spec->Values = values;
    spec->Comment = comment;
    return spec;
fail:
    go_ast_list_free(&names.list_);
    go_ast_list_free(&values.list_);
    return NULL;
}

static bool bracket_type_spec(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstTypeSpec *spec) {
    GoAstPos open = cursor->pos;
    GoAstNode *len = NULL;
    go_parse_cursor_next(cursor);
    if (cursor->token == GO_TOK_IDENT) {
        len = go_parse_ident(cursor);
        if (!len) return false;
        if (cursor->token != GO_TOK_LBRACK) {
            ++*rules->level;
            len = go_parse_primary(cursor, rules, len);
            if (len) len = go_parse_binary(cursor, rules, len, GO_LOWEST_PREC + 1);
            --*rules->level;
            if (!len) return false;
        }
        GoParseTypeParam first = go_parse_extract_name(go_parse_nodes(cursor->state), len, cursor->token == GO_TOK_COMMA);
        if (first.name && (first.type || cursor->token != GO_TOK_RBRACK)) {
            return go_parse_generic_type(cursor, rules, spec, open, first);
        }
    }
    spec->Type = go_parse_array_type(cursor, rules, open, len);
    return spec->Type != NULL;
}

static GoAstNode *type_spec(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstCommentGroup *doc) {
    GoAstIdent *name = go_parse_ident(cursor);
    if (!name) return NULL;
    GoAstTypeSpec *spec = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_TypeSpec);
    spec->Doc = doc;
    spec->Name = name;
    if (cursor->token == GO_TOK_LBRACK) {
        if (!bracket_type_spec(cursor, rules, spec)) return NULL;
    } else {
        if (cursor->token == GO_TOK_ASSIGN) {
            spec->Assign = cursor->pos;
            go_parse_cursor_next(cursor);
        }
        spec->Type = go_parse_type(cursor, rules);
        if (!spec->Type) return NULL;
    }
    return go_parse_expect_semi(cursor, rules->stmt_start, &spec->Comment) ? spec : NULL;
}

static GoAstNode *decl_spec(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstCommentGroup *doc,
                            GoToken keyword) {
    if (keyword == GO_TOK_IMPORT) {
        GoAstImportSpec *spec = go_parse_import_spec(cursor, doc, rules->stmt_start, rules->expr_end);
        if (spec) go_ast_list_push(&rules->imports->list_, &spec, sizeof(spec));
        return spec;
    }
    if (keyword == GO_TOK_TYPE) return type_spec(cursor, rules, doc);
    return value_spec(cursor, rules, doc, keyword);
}

static GoAstNode *general_decl(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstCommentGroup *doc = cursor->lead_comment, *ignored;
    GoToken keyword = cursor->token;
    GoAstPos pos;
    if (!go_parse_expect(cursor, keyword, false, &pos)) return NULL;

    GoAstGenDecl *decl = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_GenDecl);
    decl->Doc = doc;
    decl->TokPos = pos;
    decl->Tok_ = keyword;
    if (cursor->token == GO_TOK_LPAREN) {
        decl->Lparen = cursor->pos;
        go_parse_cursor_next(cursor);
        while (cursor->token != GO_TOK_RPAREN && cursor->token != GO_TOK_EOF_) {
            GoAstNode *spec = decl_spec(cursor, rules, cursor->lead_comment, keyword);
            if (!spec) return NULL;
            go_ast_list_push(&decl->Specs.list_, &spec, sizeof(spec));
        }
        if (!go_parse_expect(cursor, GO_TOK_RPAREN, false, &decl->Rparen) ||
            !go_parse_expect_semi(cursor, rules->stmt_start, &ignored)) return NULL;
    } else {
        GoAstNode *spec = decl_spec(cursor, rules, NULL, keyword);
        if (!spec) return NULL;
        go_ast_list_push(&decl->Specs.list_, &spec, sizeof(spec));
    }
    return decl;
}

static bool function_body(GoParseCursor *cursor, const GoParseExprRules *rules, GoAstBlockStmt **body) {
    GoAstCommentGroup *ignored;
    *body = NULL;
    if (cursor->token == GO_TOK_SEMICOLON) {
        go_parse_cursor_next(cursor);
        if (cursor->token != GO_TOK_LBRACE) return true;
        if (!go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("unexpected semicolon or newline before {"))) {
            return false;
        }
    }
    if (cursor->token == GO_TOK_LBRACE) {
        *body = go_parse_block(cursor, rules);
        if (!*body) return false;
    }
    return go_parse_expect_semi(cursor, rules->stmt_start, &ignored);
}

static GoAstNode *function_decl(GoParseCursor *cursor, const GoParseExprRules *rules) {
    GoAstCommentGroup *doc = cursor->lead_comment;
    GoAstPos pos;
    if (!go_parse_expect(cursor, GO_TOK_FUNC, false, &pos)) return NULL;
    GoAstFieldList *receiver = NULL;
    if (cursor->token == GO_TOK_LPAREN && !go_parse_parameters(cursor, rules, false, &receiver)) return NULL;
    GoAstIdent *name = go_parse_ident(cursor);
    if (!name) return NULL;
    GoAstFieldList *type_params = NULL;
    if (cursor->token == GO_TOK_LBRACK) {
        if (!go_parse_type_parameters(cursor, rules, &type_params)) return NULL;
        if (receiver && type_params) {
            if (!go_parse_syntax_error(cursor->state, type_params->Opening, SV_LIT("method must have no type parameters"))) {
                return NULL;
            }
            type_params = NULL;
        }
    }
    GoAstFieldList *params, *results;
    GoAstBlockStmt *body;
    if (!go_parse_parameters(cursor, rules, false, &params) || !go_parse_parameters(cursor, rules, true, &results) ||
        !function_body(cursor, rules, &body)) return NULL;

    GoAstStorage *nodes = go_parse_nodes(cursor->state);
    GoAstFuncType *type = go_ast_new_node(nodes, GO_AST_FuncType);
    type->Func = pos;
    type->TypeParams = type_params;
    type->Params = params;
    type->Results = results;
    GoAstFuncDecl *decl = go_ast_new_node(nodes, GO_AST_FuncDecl);
    decl->Doc = doc;
    decl->Recv = receiver;
    decl->Name = name;
    decl->Type = type;
    decl->Body = body;
    return decl;
}

GoAstNode *go_parse_decl(GoParseCursor *cursor, const GoParseExprRules *rules, const uint64_t sync[2]) {
    switch (cursor->token) {
        case GO_TOK_IMPORT: case GO_TOK_CONST: case GO_TOK_VAR: case GO_TOK_TYPE:
            return general_decl(cursor, rules);
        case GO_TOK_FUNC:
            return function_decl(cursor, rules);
        default: {
            GoAstPos pos = cursor->pos;
            if (!go_parse_error_expected(cursor, pos, SV_LIT("declaration"))) return NULL;
            go_parse_advance(cursor, sync);
            GoAstBadDecl *bad = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_BadDecl);
            bad->From = pos;
            bad->To = cursor->pos;
            return bad;
        }
    }
}

static GoAstFile *file_syntax(GoParseCursor *cursor, const GoParseExprRules *rules, const uint64_t decl_start[2]) {
    GoAstPos package;
    GoAstCommentGroup *doc = cursor->lead_comment, *ignored;
    if (cursor->state->errors.len || !go_parse_expect(cursor, GO_TOK_PACKAGE, false, &package)) return NULL;
    GoAstIdent *name = go_parse_ident(cursor);
    if (!name || !go_parse_expect_semi(cursor, rules->stmt_start, &ignored) || cursor->state->errors.len) return NULL;

    GoAstNodeArray decls = {0};
    GoToken previous = GO_TOK_IMPORT;
    while (cursor->token != GO_TOK_EOF_) {
        if (cursor->token == GO_TOK_IMPORT && previous != GO_TOK_IMPORT &&
            !go_parse_syntax_error(cursor->state, cursor->pos, SV_LIT("imports must appear before other declarations"))) {
            goto fail;
        }
        previous = cursor->token;
        GoAstNode *decl = go_parse_decl(cursor, rules, decl_start);
        if (!decl) goto fail;
        go_ast_list_push(&decls.list_, &decl, sizeof(decl));
    }

    GoAstFile *file = go_ast_new_node(go_parse_nodes(cursor->state), GO_AST_File);
    file->Doc = doc;
    file->Package = package;
    file->Name = name;
    file->Decls = decls;
    file->Imports = *rules->imports;
    rules->imports->list_ = (GoAstList){0};
    file->Comments = cursor->comments;
    cursor->comments.list_ = (GoAstList){0};
    return file;
fail:
    go_ast_list_free(&decls.list_);
    return NULL;
}

void go_parse_file(StrView source, GoParseOptions options, GoParseResult *out) {
    static const GoToken stmt_tokens[] = {
        GO_TOK_BREAK, GO_TOK_CONST, GO_TOK_CONTINUE, GO_TOK_DEFER, GO_TOK_FALLTHROUGH, GO_TOK_FOR, GO_TOK_GO,
        GO_TOK_GOTO, GO_TOK_IF, GO_TOK_RETURN, GO_TOK_SELECT, GO_TOK_SWITCH, GO_TOK_TYPE, GO_TOK_VAR,
    };
    static const GoToken decl_tokens[] = {GO_TOK_IMPORT, GO_TOK_CONST, GO_TOK_TYPE, GO_TOK_VAR};
    static const GoToken expr_tokens[] = {
        GO_TOK_COMMA, GO_TOK_COLON, GO_TOK_SEMICOLON, GO_TOK_RPAREN, GO_TOK_RBRACK, GO_TOK_RBRACE,
    };
    uint64_t stmt_start[2] = {0}, decl_start[2] = {0}, expr_end[2] = {0};
    token_set(stmt_start, stmt_tokens, COUNT_OF(stmt_tokens));
    token_set(decl_start, decl_tokens, COUNT_OF(decl_tokens));
    token_set(expr_end, expr_tokens, COUNT_OF(expr_tokens));

    GoParseState state;
    GoAstImportSpecArray imports = {0};
    GoParseCursor cursor = {0};
    int level = 0;
    bool in_rhs = false;
    GoParseExprRules rules = {
        .level = &level, .in_rhs = &in_rhs, .imports = &imports, .expr_end = expr_end, .stmt_start = stmt_start,
    };
    go_parse_state_init(&state, source, options.all_errors, options.max_nest);
    go_parse_cursor_init(&cursor, &state, source, options.parse_comments);
    go_parse_cursor_next(&cursor);
    GoAstFile *file = file_syntax(&cursor, &rules, decl_start);
    go_parse_cursor_free(&cursor);
    go_ast_list_free(&imports.list_);
    if (!file) {
        GoAstStorage *nodes = go_parse_nodes(&state);
        file = go_ast_new_node(nodes, GO_AST_File);
        file->Name = go_ast_new_node(nodes, GO_AST_Ident);
    }
    file->FileStart = 1;
    file->FileEnd = 1 + state.size;
    go_parse_sort_errors(&state);
    *out = (GoParseResult){
        .arena = go_parse_take_nodes(&state),
        .file = file,
        .errors = state.errors,
        .lines = state.lines,
    };
}

void go_parse_errors_free(GoParseErrors *errors) {
    for (size_t i = 0; i < errors->len; ++i) str_free(&errors->items[i].message);
    array_free(errors);
}

void go_parse_result_free(GoParseResult *result) {
    go_ast_storage_free(result->arena);
    go_parse_errors_free(&result->errors);
    array_free(&result->lines);
    result->arena = NULL;
    result->file = NULL;
}

static void scan_error(void *context, int offset, StrView message) {
    go_parse_scanner_error(context, offset, message);
}

void go_parse_scan(StrView source, GoParseTokens *tokens, GoParseErrors *errors) {
    GoParseState state;
    GoScanner scanner;
    if (errors) go_parse_state_init(&state, source, true, 0);
    go_scan_init(&scanner, source, errors ? scan_error : NULL, &state);
    GoParseToken token;
    *tokens = (GoParseTokens){0};
    do {
        token = (GoParseToken){0};
        GoAstPos string_end = 0;
        token.token = go_scan_next(&scanner, &token.pos, &token.literal, &string_end);
        token.end = go_parse_token_end(source, token.token, token.pos, string_end, str_view(&token.literal));
        array_push(tokens, token);
    } while (token.token != GO_TOK_EOF_);
    if (errors) {
        *errors = state.errors;
        state.errors = (GoParseErrors){0};
        go_parse_state_free(&state);
    }
}

void go_parse_tokens_free(GoParseTokens *tokens) {
    for (size_t i = 0; i < tokens->len; ++i) str_free(&tokens->items[i].literal);
    array_free(tokens);
}
