#include "apl_lsp_references.h"

const AplToken *apl_lsp_token_at(const AplTokens *line, int col, bool allow_end) {
    for (size_t i = 0; i < line->len; i++) {
        const AplToken *token = &line->items[i];
        if (col >= token->col && col < token->end) return token;
    }
    if (!allow_end) return NULL;
    for (size_t i = 0; i < line->len; i++) {
        const AplToken *token = &line->items[i];
        if (col == token->end && token->kind != APL_TOK_COMMENT) return token;
    }
    return NULL;
}

bool apl_lsp_name_at(const AplTokens *line, int col, AplNameSpan *name) {
    const AplToken *token = apl_lsp_token_at(line, col, true);
    if (!token || (token->kind != APL_TOK_NAME && token->kind != APL_TOK_QUAL_NAME)) return false;
    *name = (AplNameSpan){token->text, token->col, token->end};
    if (token->kind == APL_TOK_QUAL_NAME) {
        const size_t dot = sv_find_char(token->text, '.', (size_t)(col - token->col));
        if (dot != SV_NPOS) {
            name->text.len = dot;
            name->end = token->col + (int)dot;
        }
    }
    return true;
}

bool apl_lsp_rename_target(const AplTokens *line, int col, AplNameSpan *name) {
    if (!apl_lsp_name_at(line, col, name)) return false;
    const size_t dot = sv_rfind_char(name->text, '.');
    if (dot != SV_NPOS) {
        name->text = sv_tail(name->text, dot + 1);
        name->col += (int)(dot + 1);
    }
    return true;
}

bool apl_lsp_valid_rename(StrView name) {
    AplTokens tokens = apl_lex_line(name);
    const bool valid = tokens.len == 1 && tokens.items[0].kind == APL_TOK_NAME && sv_eq(tokens.items[0].text, name);
    apl_tokens_free(&tokens);
    return valid;
}

void apl_lsp_visit_references(const AplTokens *lines, size_t count, StrView name,
                              AplReferenceVisit visit, void *context) {
    for (size_t i = 0; i < count; i++) {
        const AplTokens *line = &lines[i];
        for (size_t j = 0; j < line->len; j++) {
            const AplToken *token = &line->items[j];
            if (token->kind == APL_TOK_NAME && sv_eq(token->text, name)) {
                visit(i, token->col, token->end, false, context);
            } else if (token->kind == APL_TOK_QUAL_NAME) {
                StrView rest = token->text, segment;
                int start = token->col;
                while (sv_split_next(&rest, '.', &segment)) {
                    const int end = start + (int)segment.len;
                    if (sv_eq(segment, name)) visit(i, start, end, true, context);
                    if (rest.ptr) start = end + 1;
                }
            }
        }
    }
}
