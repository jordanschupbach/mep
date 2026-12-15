#include "bash_parse_recovery.h"

#include "bash_parse_lex.h"

enum { MAX_PARSE_DEPTH = 1000 };

void bash_recovery_free(BashRecovery *state) {
    array_free(&state->open);
    *state = (BashRecovery){0};
}

void bash_recovery_open(BashRecovery *state, const char *keyword, int line) {
    BashOpenCommand command = {keyword, line};
    array_push(&state->open, command);
}

void bash_recovery_close(BashRecovery *state) {
    --state->open.len;
}

bool bash_recovery_enter(BashRecovery *state) {
    if (++state->depth <= MAX_PARSE_DEPTH) return true;
    state->depth = 0;
    return false;
}

void bash_recovery_leave(BashRecovery *state) {
    if (state->depth > 0) --state->depth;
}

size_t bash_recovery_next_line(BashRecovery *state, StrView source, size_t cursor, size_t error) {
    state->recovering = true;
    state->depth = 0;
    size_t from = cursor > error ? cursor : error;
    size_t newline = sv_find_char(source, '\n', from);
    return newline == SV_NPOS ? SV_NPOS : newline + 1;
}

BashUnexpected bash_recovery_unexpected(const BashRecovery *state, StrView text, size_t pos,
                                        bool word_wanted, StrView op, Str *message) {
    if (pos >= text.len && !word_wanted) {
        str_append_cstr(message, "syntax error: unexpected end of file");
        if (state->open.len) {
            BashOpenCommand command = array_last(&state->open);
            str_appendf(message, " from `%s' command on line %d", command.keyword, command.line);
        }
        return (BashUnexpected){pos, "unexpected-eof"};
    }

    StrView token = op;
    size_t width = op.len;
    if (pos >= text.len || sv_eq(op, SV_LIT("\n"))) {
        token = SV_LIT("newline");
        width = pos >= text.len ? 0 : 1;
    } else if (!op.len) {
        token = bash_lex_token_text(text, pos);
        if (!token.len) token = sv_make(text.ptr + pos, 1);
        width = token.len;
    }
    str_append_cstr(message, "syntax error near unexpected token `");
    str_append(message, token);
    str_push(message, '\'');
    return (BashUnexpected){pos + width, "syntax-error"};
}
