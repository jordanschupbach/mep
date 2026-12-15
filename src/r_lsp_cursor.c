#include "r_lsp_cursor.h"

#include <ctype.h>

typedef enum { CALL, INDEX, PAREN, BRACE } BracketKind;

typedef struct {
    BracketKind kind;
    StrView callee, package;
    int argument;
    bool named;
} Bracket;

static bool starts_at_or_after(RLexRange range, int line, int col) {
    return range.line == line ? range.col >= col : range.line > line;
}

static size_t name_start(StrView text, size_t end) {
    while (end) {
        unsigned char ch = (unsigned char)text.ptr[end - 1];
        if (!isalnum(ch) && ch != '.' && ch != '_' && ch < 0x80) break;
        --end;
    }
    return end;
}

RCursorContext r_lsp_cursor_context(const StrView *lines, size_t count, int line, int col) {
    RCursorContext result = {0};
    RLexResult lex = r_lsp_tokenize(lines, count, true);
    bool roxygen = false;
    for (size_t i = 0; i < lex.comments.len; ++i) {
        const RLexComment *comment = &lex.comments.items[i];
        if (comment->range.line == line && col > comment->range.col) {
            result.in_comment = true;
            roxygen = comment->roxygen;
        }
    }

    ARRAY(Bracket) brackets = {0};
    StrView previous_name = {0}, previous_package = {0};
    bool previous_namespace = false;
    for (size_t i = 0; i < lex.tokens.len; ++i) {
        const RLexToken *token = &lex.tokens.items[i];
        if (starts_at_or_after(token->range, line, col)) break;
        if (token->kind == R_TOKEN_STR && r_lsp_range_contains(token->range, line, col)) result.in_string = true;
        StrView text = str_view(&token->text);
        switch (token->kind) {
        case R_TOKEN_LPAREN: {
            Bracket bracket = {.kind = previous_name.len ? CALL : PAREN, .callee = previous_name,
                               .package = previous_package};
            array_push(&brackets, bracket);
            break;
        }
        case R_TOKEN_LBRACKET:
        case R_TOKEN_DBL_LBRACKET:
            array_push(&brackets, ((Bracket){.kind = INDEX}));
            break;
        case R_TOKEN_LBRACE:
            array_push(&brackets, ((Bracket){.kind = BRACE}));
            break;
        case R_TOKEN_RPAREN:
        case R_TOKEN_RBRACKET:
        case R_TOKEN_RBRACE:
            if (brackets.len) --brackets.len;
            break;
        case R_TOKEN_COMMA:
            if (brackets.len) {
                Bracket *current = &brackets.items[brackets.len - 1];
                ++current->argument;
                current->named = false;
            }
            break;
        case R_TOKEN_OP:
            if (brackets.len && sv_eq_cstr(text, "=")) brackets.items[brackets.len - 1].named = true;
            break;
        default: break;
        }

        bool namespace_op = token->kind == R_TOKEN_OP && (sv_eq_cstr(text, "::") || sv_eq_cstr(text, ":::"));
        if (token->kind == R_TOKEN_IDENT) {
            previous_package = previous_namespace ? previous_name : (StrView){0};
            previous_name = text;
        } else if (!namespace_op) {
            previous_package = (StrView){0};
            previous_name = (StrView){0};
        }
        previous_namespace = namespace_op;
    }
    for (size_t i = brackets.len; i-- > 0;) {
        const Bracket *bracket = &brackets.items[i];
        if (bracket->kind == BRACE) break;
        if (bracket->kind != CALL) continue;
        result.callee = str_from(bracket->callee);
        result.callee_package = str_from(bracket->package);
        result.arg_index = bracket->argument;
        result.named_arg = bracket->named;
        break;
    }
    array_free(&brackets);
    r_lsp_lex_free(&lex);

    StrView text = line >= 0 && (size_t)line < count ? lines[line] : SV_LIT("");
    size_t end = (size_t)col < text.len ? (size_t)col : text.len;
    size_t start = name_start(text, end);
    result.word = sv_sub(text, start, end - start);
    result.word_start = (int)start;
    if (start) {
        char before = text.ptr[start - 1];
        result.after_at = before == '@' && roxygen;
        if (before == '$' || (before == '@' && !roxygen)) {
            size_t object_end = start - 1;
            size_t object_start = name_start(text, object_end);
            result.dollar_object = sv_sub(text, object_start, object_end - object_start);
        }
        if (start >= 2 && before == ':' && text.ptr[start - 2] == ':') {
            size_t package_end = start - 2;
            if (package_end && text.ptr[package_end - 1] == ':') --package_end;
            size_t package_start = name_start(text, package_end);
            result.namespace_package = sv_sub(text, package_start, package_end - package_start);
        }
    }
    return result;
}

void r_lsp_cursor_context_free(RCursorContext *cursor) {
    str_free(&cursor->callee);
    str_free(&cursor->callee_package);
}

static void add_param(StrList *out, StrView param) {
    size_t start = 0;
    while (start < param.len && isspace((unsigned char)param.ptr[start])) ++start;
    while (param.len > start && isspace((unsigned char)param.ptr[param.len - 1])) --param.len;
    if (param.len > start) strlist_push(out, sv_tail(param, start));
}

StrList r_lsp_split_params(StrView params) {
    StrList result = {0};
    int depth = 0;
    char quote = '\0';
    size_t start = 0;
    for (size_t i = 0; i < params.len; ++i) {
        char ch = params.ptr[i];
        if (quote) {
            if (ch == '\\' && i + 1 < params.len) ++i;
            else if (ch == quote) quote = '\0';
            continue;
        }
        if (ch == '"' || ch == '\'') quote = ch;
        else if (ch == '(' || ch == '[' || ch == '{') ++depth;
        else if (ch == ')' || ch == ']' || ch == '}') --depth;
        else if (ch == ',' && depth == 0) {
            add_param(&result, sv_sub(params, start, i - start));
            start = i + 1;
        }
    }
    add_param(&result, sv_tail(params, start));
    return result;
}

int r_lsp_active_param(size_t count, StrView last, int argument) {
    if (!count) return -1;
    if (argument < (int)count) return argument;
    return sv_eq_cstr(last, "...") ? (int)count - 1 : -1;
}
