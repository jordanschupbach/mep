#include "maxima_lsp_position.h"
#include "maxima_operators.h"
#include "base/fs.h"

#include <limits.h>
#include <string.h>

MxLspWord mx_lsp_name_at(StrView line, int col) {
    const int length = line.len > INT_MAX ? INT_MAX : (int)line.len;
    int cursor = col < length ? col : length;
    if (cursor > 0 && (cursor == length || !mx_lex_is_name_char(line.ptr[cursor])) &&
        mx_lex_is_name_char(line.ptr[cursor - 1])) {
        --cursor;
    }
    if (cursor < 0 || cursor >= length || !mx_lex_is_name_char(line.ptr[cursor])) return (MxLspWord){0};

    int start = cursor;
    while (start > 0 && mx_lex_is_name_char(line.ptr[start - 1])) --start;
    if (!mx_lex_is_name_start(line.ptr[start])) return (MxLspWord){0};

    int end = cursor + 1;
    while (end < length && mx_lex_is_name_char(line.ptr[end])) ++end;
    return (MxLspWord){.text = sv_make(line.ptr + start, (size_t)(end - start)), .start = start, .end = end};
}

const MaximaLspVocabEntry *mx_lsp_operator_at(StrView line, int col, int *start, int *end) {
    if (col < 0 || col == INT_MAX || (size_t)col >= line.len) return NULL;
    size_t count;
    const MxLexOperator *operators = mx_lex_operators(&count);
    for (size_t i = 0; i < count; ++i) {
        const char *spelling = operators[i].text;
        if (*spelling == '\0' || mx_lex_is_name_start(*spelling)) continue;
        const int length = (int)strlen(spelling);
        const int first = col >= length ? col - length + 1 : 0;
        for (int pos = first; pos <= col; ++pos) {
            if (pos > INT_MAX - length || (size_t)length > line.len - (size_t)pos ||
                memcmp(line.ptr + pos, spelling, (size_t)length) != 0) continue;
            const MaximaLspVocabEntry *entry = maxima_lsp_find_vocab(spelling, (size_t)length);
            if (entry == NULL) continue;
            *start = pos;
            *end = pos + length;
            return entry;
        }
    }
    return NULL;
}

MxLspCall mx_lsp_call_at(const MxLexToken *tokens, size_t count, int line, int col) {
    ARRAY(MxLspCall) stack = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        const MxLexToken *token = &tokens[i];
        if (token->range.line > line || (token->range.line == line && token->range.col >= col)) break;
        switch (token->kind) {
            case MX_LEX_LPAREN: {
                MxLspCall frame = {0};
                if (i > 0 && tokens[i - 1].kind == MX_LEX_IDENT) frame.name = tokens[i - 1].text;
                array_push(&stack, frame);
                break;
            }
            case MX_LEX_LBRACKET:
            case MX_LEX_LBRACE:
                array_push(&stack, (MxLspCall){0});
                break;
            case MX_LEX_RPAREN:
            case MX_LEX_RBRACKET:
            case MX_LEX_RBRACE:
                if (stack.len) --stack.len;
                break;
            case MX_LEX_COMMA:
                if (stack.len && array_last(&stack).arg < INT_MAX) ++array_last(&stack).arg;
                break;
            case MX_LEX_SEMI:
            case MX_LEX_DOLLAR:
                array_clear(&stack);
                break;
            default:
                break;
        }
    }
    while (stack.len && array_last(&stack).name.len == 0) --stack.len;
    const MxLspCall frame = stack.len ? array_last(&stack) : (MxLspCall){0};
    array_free(&stack);
    return frame;
}

const MxLexToken *mx_lsp_load_argument(const MxLexToken *tokens, size_t count) {
    if (count < 3 || tokens[0].kind != MX_LEX_IDENT || tokens[1].kind != MX_LEX_LPAREN ||
        tokens[2].kind != MX_LEX_STR) return NULL;
    const StrView name = tokens[0].text;
    return sv_eq_cstr(name, "load") || sv_eq_cstr(name, "batch") || sv_eq_cstr(name, "batchload")
               ? &tokens[2] : NULL;
}

MxLspParseFlags mx_lsp_parse_flags(const MxLexToken *tokens, size_t count) {
    MxPackageNames packages = ARRAY_INIT;
    mx_scan_loaded_packages(tokens, count, &packages);
    MxLspParseFlags flags = {.has_packages = packages.len != 0};
    array_free(&packages);

    for (size_t i = 1; i < count; ++i) {
        if (tokens[i - 1].kind != MX_LEX_IDENT || tokens[i].kind != MX_LEX_LPAREN) continue;
        const StrView name = tokens[i - 1].text;
        if (sv_eq_cstr(name, "kill") || sv_eq_cstr(name, "remfunction") || sv_eq_cstr(name, "remvalue") ||
            sv_eq_cstr(name, "translate") || sv_eq_cstr(name, "compile")) {
            flags.kills_definitions = true;
            break;
        }
    }
    return flags;
}

const MxLexToken *mx_lsp_load_argument_at(const MxLexToken *tokens, size_t count, int line, int col) {
    for (size_t i = 0; i < count; ++i) {
        const MxLexToken *arg = mx_lsp_load_argument(tokens + i, count - i);
        if (arg && mx_lex_range_contains(arg->range, line, col)) return arg;
    }
    return NULL;
}

Str mx_lsp_existing_load_path(StrView directory, StrView target) {
    if (directory.len == 0) return (Str)STR_INIT;
    Str path = path_join(directory, target);
    if (!fs_exists(str_cstr(&path))) str_free(&path);
    return path;
}
