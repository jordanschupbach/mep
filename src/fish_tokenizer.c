#include "fish_tokenizer.h"
#include "fish_parse_token.h"

#include "base/array.h"

typedef ARRAY(size_t) SizeStack;

FishTokenizer fish_tokenizer(const char32_t *text, size_t len, unsigned flags) {
    return (FishTokenizer){
        .text = text, .len = len, .has_next = true, .at_command_position = true,
        .brace_parser = !(flags & FISH_TOK_ARGUMENT_LIST),
        .accept_unfinished = (flags & FISH_TOK_ACCEPT_UNFINISHED) != 0,
        .show_comments = (flags & FISH_TOK_SHOW_COMMENTS) != 0,
        .show_blank_lines = (flags & FISH_TOK_SHOW_BLANK_LINES) != 0,
        .continue_after_error = (flags & FISH_TOK_CONTINUE_AFTER_ERROR) != 0,
    };
}

static char32_t at(const FishTokenizer *state, size_t index) {
    return index < state->len ? state->text[index] : 0;
}

static bool space_not_nl(char32_t c) {
    return c != '\n' && fish_validation_whitespace(c);
}

static bool pipe_or_redir(const FishTokenizer *state, FishPipeOrRedir *out) {
    return fish_pipe_or_redir(state->text + state->cursor, state->len - state->cursor, out);
}

static FishToken error_token(FishTokenizer *state, FishTokenError e, size_t token_start, size_t error_loc, long token_length, size_t error_len) {
    if (token_length >= 0 && state->continue_after_error) {
        state->cursor = error_loc + (size_t)token_length;
    } else {
        state->has_next = false;
    }
    FishToken t = {0};
    t.type = FISH_TOKEN_Error;
    t.offset = token_start;
    t.length = token_length >= 0 ? (size_t)token_length : state->cursor - token_start;
    t.error_offset = error_loc - token_start;
    t.error_length = error_len;
    t.error = e;
    return t;
}

static bool opening_quote(FishTokenizer *state, const FishTokenizerOps *ops, SizeStack *quoted_cmdsubs,
                          size_t paren_depth, char32_t quote, size_t *err) {
    if (ops->quote) ops->quote(ops->ctx, state->cursor);
    const size_t end = fish_quote_end(state->text, state->len, state->cursor, quote);
    if (end != SIZE_MAX) {
        size_t one_past = end + 1;
        if (state->text[end] == '$') {
            one_past = end;
            array_push(quoted_cmdsubs, paren_depth);
        }
        state->cursor = end;
        if (ops->quote) ops->quote(ops->ctx, one_past);
        return true;
    }
    *err = state->cursor;
    state->cursor = state->len;
    return false;
}

static FishToken read_string(FishTokenizer *state, const FishTokenizerOps *ops) {
    enum { kSubshell = 1, kArray = 2, kCurly = 4, kEscape = 8 };
    unsigned mode = 0;
    SizeStack paren_offsets = ARRAY_INIT, brace_offsets = ARRAY_INIT, quoted_cmdsubs = ARRAY_INIT;
    ARRAY(char32_t) expecting = ARRAY_INIT;
    FishToken result;
    size_t slice_offset = 0;
    const size_t buff_start = state->cursor;
    bool is_token_begin = true;
    while (state->cursor != state->len) {
        const char32_t c = state->text[state->cursor];
        if (mode & kEscape) {
            mode &= ~(unsigned)kEscape;
        } else if (c == '\\') {
            mode |= kEscape;
        } else if (c == '#' && is_token_begin) {
            state->cursor = fish_comment_end(state->text, state->len, state->cursor) - 1;
        } else if (c == '(') {
            array_push(&paren_offsets, state->cursor);
            array_push(&expecting, ')');
            mode |= kSubshell;
        } else if (c == '{') {
            array_push(&brace_offsets, state->cursor);
            array_push(&expecting, '}');
            mode |= kCurly;
        } else if (c == ')') {
            if (expecting.len && array_last(&expecting) == '}') {
                result = error_token(state, FISH_TOKERR_ExpectedBcloseFoundPclose, state->cursor, state->cursor, 1, 1);
                goto finish;
            }
            if (!paren_offsets.len) {
                result = error_token(state, FISH_TOKERR_ClosingUnopenedSubshell, state->cursor, state->cursor, 1, 1);
                goto finish;
            }
            paren_offsets.len--;
            if (!paren_offsets.len) mode &= ~(unsigned)kSubshell;
            expecting.len--;
            if (quoted_cmdsubs.len && array_last(&quoted_cmdsubs) == paren_offsets.len) {
                quoted_cmdsubs.len--;
                size_t err = 0;
                if (!opening_quote(state, ops, &quoted_cmdsubs, paren_offsets.len, '"', &err)) {
                    if (!state->accept_unfinished) {
                        result = error_token(state, FISH_TOKERR_UnterminatedQuote, buff_start, err, -1, 0);
                        goto finish;
                    }
                    break;
                }
            }
        } else if (c == '}') {
            if (expecting.len && array_last(&expecting) == ')') {
                result = error_token(state, FISH_TOKERR_ExpectedPcloseFoundBclose, state->cursor, state->cursor, 1, 1);
                goto finish;
            }
            if (!brace_offsets.len) break;
            brace_offsets.len--;
            if (!brace_offsets.len) mode &= ~(unsigned)kCurly;
            expecting.len--;
        } else if (c == '[') {
            if (state->cursor != buff_start) {
                mode |= kArray;
                slice_offset = state->cursor;
            }
        } else if (c == ']' && (mode & kArray)) {
            mode &= ~(unsigned)kArray;
        } else if (c == '\'' || c == '"') {
            size_t err = 0;
            if (!opening_quote(state, ops, &quoted_cmdsubs, paren_offsets.len, c, &err)) {
                if (!state->accept_unfinished) {
                    result = error_token(state, FISH_TOKERR_UnterminatedQuote, buff_start, err, -1, 1);
                    goto finish;
                }
                break;
            }
        } else if (mode == 0 && !fish_token_string_char(c, at(state, state->cursor + 1))) {
            break;
        }
        is_token_begin = fish_token_delimiter(c, at(state, state->cursor + 1));
        state->cursor++;
    }
    if (!state->accept_unfinished && mode != 0) {
        if (mode & kEscape) {
            result = error_token(state, FISH_TOKERR_UnterminatedEscape, buff_start, state->cursor - 1, -1, 1);
            goto finish;
        }
        if (mode & kArray) {
            result = error_token(state, FISH_TOKERR_UnterminatedSlice, buff_start, slice_offset, -1, 1);
            goto finish;
        }
        if (mode & kSubshell) {
            result = error_token(state, FISH_TOKERR_UnterminatedSubshell, buff_start, array_last(&paren_offsets), -1, 1);
            goto finish;
        }
        result = error_token(state, FISH_TOKERR_UnterminatedBrace, buff_start, array_last(&brace_offsets), -1, 1);
        goto finish;
    }
    result = (FishToken){.type = FISH_TOKEN_String, .offset = buff_start, .length = state->cursor - buff_start};
finish:
    array_free(&paren_offsets);
    array_free(&brace_offsets);
    array_free(&quoted_cmdsubs);
    array_free(&expecting);
    return result;
}

bool fish_tokenizer_next(FishTokenizer *state, const FishTokenizerOps *ops, FishToken *out) {
    if (!state->has_next) return false;
    for (;;) {
        if (at(state, state->cursor) == '\\' && at(state, state->cursor + 1) == '\n') {
            state->cursor += 2;
            state->continue_line_after_comment = true;
        } else if (state->cursor < state->len && space_not_nl(state->text[state->cursor])) {
            state->cursor++;
        } else {
            break;
        }
    }
    while (at(state, state->cursor) == '#' && state->cursor < state->len) {
        const size_t cs = state->cursor;
        state->cursor = fish_comment_end(state->text, state->len, state->cursor);
        const size_t clen = state->cursor - cs;
        if (at(state, state->cursor) == '\n' && state->cursor < state->len && state->continue_line_after_comment) state->cursor++;
        if (state->show_comments) {
            FishToken t = {0};
            t.type = FISH_TOKEN_Comment;
            t.offset = cs;
            t.length = clen;
            *out = t;
            return true;
        }
        while (state->cursor < state->len && space_not_nl(state->text[state->cursor])) state->cursor++;
    }
    state->continue_line_after_comment = false;
    const size_t start = state->cursor;
    const char32_t c = at(state, state->cursor);
    const char32_t next = at(state, state->cursor + 1);
    bool at_cmd = false;
    FishToken t = {0};
    t.offset = start;
    if (state->cursor >= state->len || c == '\0') {
        state->has_next = false;
        return false;
    }
    if (c == '\r' || c == '\n' || c == ';') {
        t.type = FISH_TOKEN_End;
        t.length = 1;
        state->cursor++;
        at_cmd = true;
        if (!state->show_blank_lines) {
            while (state->cursor < state->len) {
                const char32_t d = state->text[state->cursor];
                if (d != '\n' && d != '\r' && d != ' ' && d != '\t') break;
                state->cursor++;
            }
        }
    } else if (c == '{' && state->brace_parser && state->at_command_position) {
        state->unclosed_braces++;
        t.type = FISH_TOKEN_LeftBrace;
        t.length = 1;
        state->cursor++;
        at_cmd = true;
    } else if (c == '}') {
        if (!state->brace_parser || state->unclosed_braces == 0) {
            *out = error_token(state, FISH_TOKERR_ClosingUnopenedBrace, state->cursor, state->cursor, 1, 1);
            return true;
        }
        state->unclosed_braces--;
        t.type = FISH_TOKEN_RightBrace;
        t.length = 1;
        state->cursor++;
    } else if (c == '&' && next == '&') {
        t.type = FISH_TOKEN_AndAnd;
        t.length = 2;
        state->cursor += 2;
        at_cmd = true;
    } else if (c == '&' && (next == '>' || next == '|')) {
        FishPipeOrRedir r = {0};
        pipe_or_redir(state, &r);
        t.type = r.is_pipe ? FISH_TOKEN_Pipe : FISH_TOKEN_Redirect;
        t.length = r.consumed;
        state->cursor += r.consumed;
        at_cmd = next == '|';
    } else if (c == '&') {
        t.type = FISH_TOKEN_Background;
        t.length = 1;
        state->cursor++;
        at_cmd = true;
    } else if (c == '|' && next == '|') {
        t.type = FISH_TOKEN_OrOr;
        t.length = 2;
        state->cursor += 2;
        at_cmd = true;
    } else if (c == '|') {
        FishPipeOrRedir r = {0};
        pipe_or_redir(state, &r);
        t.type = r.is_pipe ? FISH_TOKEN_Pipe : FISH_TOKEN_Redirect;
        t.length = r.consumed;
        state->cursor += r.consumed;
        at_cmd = true;
    } else if (c == '>' || c == '<') {
        FishPipeOrRedir r = {0};
        if (pipe_or_redir(state, &r)) {
            if (r.fd < 0) {
                t = error_token(state, FISH_TOKERR_InvalidRedirect, state->cursor, state->cursor, (long)r.consumed, r.consumed);
            } else {
                t.type = r.is_pipe ? FISH_TOKEN_Pipe : FISH_TOKEN_Redirect;
                t.length = r.consumed;
                state->cursor += r.consumed;
            }
        } else {
            t = error_token(state, FISH_TOKERR_InvalidRedirect, state->cursor, state->cursor, -1, 0);
        }
    } else {
        FishPipeOrRedir r = {0};
        const bool redir = c >= '0' && c <= '9' && pipe_or_redir(state, &r);
        if (redir) {
            if (r.is_pipe && r.fd == 0) {
                t = error_token(state, FISH_TOKERR_InvalidPipe, state->cursor, state->cursor, (long)r.consumed, r.consumed);
            } else {
                t.type = r.is_pipe ? FISH_TOKEN_Pipe : FISH_TOKEN_Redirect;
                t.length = r.consumed;
                state->cursor += r.consumed;
                at_cmd = r.is_pipe;
            }
        } else {
            t = read_string(state, ops);
            if (state->brace_parser && state->at_command_position) {
                at_cmd = fish_command_prefix(state->text + t.offset, t.length);
            }
        }
    }
    if (state->brace_parser) state->at_command_position = at_cmd;
    *out = t;
    return true;
}

const char *fish_token_error_message(FishTokenError e) {
    switch (e) {
    case FISH_TOKERR_None: return "";
    case FISH_TOKERR_UnterminatedQuote: return "Unexpected end of string, quotes are not balanced";
    case FISH_TOKERR_UnterminatedSubshell: return "Unexpected end of string, expecting ')'";
    case FISH_TOKERR_UnterminatedSlice: return "Unexpected end of string, square brackets do not match";
    case FISH_TOKERR_UnterminatedEscape: return "Unexpected end of string, incomplete escape sequence";
    case FISH_TOKERR_InvalidRedirect: return "Invalid input/output redirection";
    case FISH_TOKERR_InvalidPipe: return "Cannot use stdin (fd 0) as pipe output";
    case FISH_TOKERR_ClosingUnopenedSubshell: return "Unexpected ')' for unopened parenthesis";
    case FISH_TOKERR_IllegalSlice: return "Unexpected '[' at this location";
    case FISH_TOKERR_ClosingUnopenedBrace: return "Unexpected '}' for unopened brace";
    case FISH_TOKERR_UnterminatedBrace: return "Unexpected end of string, incomplete parameter expansion";
    case FISH_TOKERR_ExpectedPcloseFoundBclose: return "Unexpected '}' found, expecting ')'";
    case FISH_TOKERR_ExpectedBcloseFoundPclose: return "Unexpected ')' found, expecting '}'";
    }
    return "";
}
