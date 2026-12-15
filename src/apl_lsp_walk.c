#include "apl_lsp_walk.h"

size_t apl_lsp_code_count(const AplTokens *tokens) {
    return tokens->len - (tokens->len && tokens->items[tokens->len - 1].kind == APL_TOK_COMMENT ? 1u : 0u);
}

static void syntax_error(const AplWalkSink *sink, int row, const AplToken *token, StrView message) {
    sink->diagnostic(sink->context, row, token->col, token->end, APL_DIAGNOSTIC_ERROR, "syntax-error", message);
}

void apl_lsp_walk_line(const AplTokens *tokens, int row, bool tradfn, bool file_function,
                      AplBracketStack *brackets, const AplWalkSink *sink) {
    bool statement_start = true;
    int pending_dfn = -1;
    const size_t count = apl_lsp_code_count(tokens);
    for (size_t i = 0; i < count; i++) {
        const AplToken *token = &tokens->items[i];
        const AplToken *next = i + 1 < count ? token + 1 : NULL;
        const bool in_dfn = brackets->brace_count > 0;
        const AplOpenBracket *top = apl_lsp_bracket_top(brackets);
        const bool in_group = top && top->token->kind != APL_TOK_LBRACE;
        const bool at_start = statement_start && !in_group;
        statement_start = false;

        AplTokenIssues issues = apl_lsp_token_issues(token, next, i == 0, at_start, in_dfn);
        for (size_t j = 0; j < issues.count; j++) {
            const AplTokenIssue *issue = &issues.items[j];
            sink->diagnostic(sink->context, row, token->col, issue->end_col, issue->severity,
                             issue->code, str_view(&issue->message));
        }
        apl_lsp_token_issues_free(&issues);

        switch (token->kind) {
        case APL_TOK_DEL:
            if (in_dfn || !at_start) break;
            if (tradfn && !file_function) {
                sink->close_tradfn(sink->context, row, i);
            } else if (file_function) {
                syntax_error(sink, row, token, SV_LIT("∇ inside a function file"));
            } else {
                if (brackets->len) sink->unclosed_brackets(sink->context);
                if (next) sink->open_tradfn(sink->context, row, count, i + 1);
                else syntax_error(sink, row, token, SV_LIT("∇ without a function header"));
            }
            // The rest of a delimiter statement is a header or an ignored closing suffix.
            return;
        case APL_TOK_KEYWORD:
            if (at_start) sink->keyword(sink->context, row, count, i);
            break;
        case APL_TOK_NAME:
        case APL_TOK_QUAL_NAME:
            if (!at_start || !next) break;
            if (!in_dfn && token->kind == APL_TOK_NAME && next->kind == APL_TOK_COLON) {
                if (tradfn) sink->label(sink->context, row, i);
                i++;
                statement_start = true;
            } else if (next->kind == APL_TOK_ASSIGN) {
                const int definition = sink->assignment(sink->context, row, i);
                if (definition >= 0) pending_dfn = definition;
            }
            break;
        case APL_TOK_SPECIAL: {
            const AplDfnUse use = apl_lsp_dfn_use(brackets, token, next);
            if (use.definition >= 0) sink->dfn_use(sink->context, use, token->text);
            break;
        }
        case APL_TOK_DIAMOND:
            statement_start = !in_group;
            break;
        case APL_TOK_LPAREN:
        case APL_TOK_LBRACKET:
            apl_lsp_bracket_push(brackets, token, row, -1);
            break;
        case APL_TOK_LBRACE:
            apl_lsp_bracket_push(brackets, token, row, pending_dfn);
            pending_dfn = -1;
            statement_start = true;
            break;
        case APL_TOK_RPAREN:
        case APL_TOK_RBRACKET:
        case APL_TOK_RBRACE: {
            AplBracketClose closed = apl_lsp_bracket_close(brackets, token);
            if (!closed.matched) {
                sink->diagnostic(sink->context, row, token->col, token->end, APL_DIAGNOSTIC_ERROR,
                                 "unbalanced", str_view(&closed.error));
            } else if (token->kind == APL_TOK_RBRACE) {
                sink->close_dfn(sink->context, &closed.opener, row, token->end);
            }
            str_free(&closed.error);
            break;
        }
        default:
            break;
        }
    }
}
