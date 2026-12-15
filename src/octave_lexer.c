#include "octave_lexer.h"

void octave_tokens_push(OctaveTokenBuffer *tokens, OctaveLexToken token) { array_push(tokens, token); }

static OctaveLexToken clone_token(const OctaveLexToken *token) {
    OctaveLexToken copy = *token;
    copy.text = str_from(str_view(&token->text));
    return copy;
}

void octave_tokens_repeat_last(OctaveTokenBuffer *tokens) {
    OctaveLexToken copy = clone_token(&tokens->items[tokens->len - 1]);
    array_push(tokens, copy);
}

void octave_tokens_free(OctaveTokenBuffer *tokens) {
    for (size_t i = 0; i < tokens->len; ++i) str_free(&tokens->items[i].text);
    array_free(tokens);
}

void octave_tokens_clone(OctaveTokenBuffer *destination, const OctaveTokenBuffer *source) {
    array_reserve(destination, source->len);
    for (size_t i = 0; i < source->len; ++i) {
        OctaveLexToken copy = clone_token(&source->items[i]);
        array_push(destination, copy);
    }
}

void octave_lexer_init(OctaveLexer *lexer, StrView source, OctaveCommentSink sink, void *context) {
    *lexer = (OctaveLexer){
        .source = str_from(source), .source_len = source.len,
        .cursor = {.line = 1, .column = 1},
        .command = {.begin = -1},
        .feedback = {.at_bos = true, .reading_script_file = true},
        .comment_sink = sink, .comment_context = context,
    };
    // Octave's file reader hands the lexer a final newline.
    if (!source.len || source.ptr[source.len - 1] != '\n') str_push(&lexer->source, '\n');
    octave_lex_stacks_init(&lexer->stacks);
}

void octave_lexer_free(OctaveLexer *lexer) {
    octave_lex_stacks_free(&lexer->stacks);
    str_free(&lexer->command.text);
    str_free(&lexer->source);
    str_free(&lexer->token.text);
}

static StrView source(const OctaveLexer *lexer) { return str_view(&lexer->source); }

static char byte_at(const OctaveLexer *lexer, size_t pos) {
    return pos < lexer->source.len ? lexer->source.ptr[pos] : '\0';
}

static OctaveLexToken *last_token(OctaveLexer *lexer) {
    return lexer->emitted ? &lexer->token : lexer->previous;
}

static StrView last_text(OctaveLexer *lexer) {
    const OctaveLexToken *token = last_token(lexer);
    return token ? str_view(&token->text) : SV_LIT("");
}

static bool prev_is(OctaveLexer *lexer, const char *word) {
    const OctaveLexToken *token = last_token(lexer);
    if (!token) return false;
    if (!strcmp(word, ",")) return token->kind == OCTAVE_TOKEN_Comma;
    if (!strcmp(word, ";")) return token->kind == OCTAVE_TOKEN_Semi;
    if (!strcmp(word, "\n")) return token->kind == OCTAVE_TOKEN_Newline;
    return token->kind == OCTAVE_TOKEN_Op && sv_eq_cstr(last_text(lexer), word);
}

static bool prev_is_binop(OctaveLexer *lexer) {
    const OctaveLexToken *token = last_token(lexer);
    if (!token) return false;
    if (token->kind == OCTAVE_TOKEN_Comma || token->kind == OCTAVE_TOKEN_Semi) return true;
    return token->kind == OCTAVE_TOKEN_Op && octave_binary_operator(last_text(lexer));
}

static bool prev_is_keyword(OctaveLexer *lexer) {
    const OctaveLexToken *token = last_token(lexer);
    StrView text = last_text(lexer);
    return token && token->kind == OCTAVE_TOKEN_Keyword && !sv_eq_cstr(text, "__FILE__") &&
           !sv_eq_cstr(text, "__LINE__");
}

static bool space_follows_prev(OctaveLexer *lexer) {
    const OctaveLexToken *token = last_token(lexer);
    return token && token->space_after;
}

static bool prev_may_be_command(OctaveLexer *lexer) {
    const OctaveLexToken *token = last_token(lexer);
    return token && token->may_be_command;
}

static void mark_prev_trailing_space(OctaveLexer *lexer) {
    OctaveLexToken *token = last_token(lexer);
    if (token && token->kind != OCTAVE_TOKEN_Newline) token->space_after = true;
}

static bool needs_comma_before(OctaveLexer *lexer) {
    return octave_lex_matrix_spacing(&lexer->stacks) && space_follows_prev(lexer) &&
           !(prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is_binop(lexer));
}

static void advance(OctaveLexer *lexer, size_t len) { octave_cursor_advance(&lexer->cursor, source(lexer), len); }

static void push_token(OctaveLexer *lexer, OctaveTokenSpan span, Str text, bool count) {
    octave_token_count(&lexer->token_count, &lexer->feedback, span.kind, count);
    lexer->token = (OctaveLexToken){
        .kind = span.kind, .begin = span.begin, .end = span.end, .line = span.line, .col = span.col,
        .after_line = span.after_line, .after_col = span.after_col, .space_after = span.space_after,
        .may_be_command = span.may_be_command, .synthetic = span.synthetic, .command_arg = span.command_arg,
        .text = text,
    };
    lexer->emitted = true;
}

static void emit(OctaveLexer *lexer, OctaveTokenKind kind, StrView text, size_t len, bool count) {
    OctaveTokenSpan span = octave_token_consume(&lexer->cursor, source(lexer), lexer->source_len, kind, len);
    push_token(lexer, span, str_from(text), count);
}

static void bump(OctaveLexer *lexer, size_t len) {
    lexer->cursor.drift += (int)len;
    OctaveLexToken *token = last_token(lexer);
    if (token) token->after_col += (int)len;
}

static void lex_error(OctaveLexer *lexer, const char *message, int line, int column) {
    push_token(lexer, octave_token_error(&lexer->cursor, lexer->source_len, line, column),
               str_from(sv_from_cstr(message)), true);
}

static void begin_command(OctaveLexer *lexer) {
    octave_lex_push_mode(&lexer->stacks, OCTAVE_LEX_COMMAND);
    octave_command_arg_reset(&lexer->command);
}

static void finish_command_arg(OctaveLexer *lexer) {
    OctaveTokenSpan span = octave_command_arg_span(&lexer->command, &lexer->cursor, lexer->source_len);
    Str text = lexer->command.text;
    lexer->command.text = (Str)STR_INIT;
    push_token(lexer, span, text, true);
    octave_command_arg_reset(&lexer->command);
}

static void cmd_append(OctaveLexer *lexer, size_t len) {
    octave_command_arg_start(&lexer->command, &lexer->cursor, lexer->source_len);
    str_append(&lexer->command.text, sv_sub(source(lexer), lexer->cursor.pos, len));
    advance(lexer, len);
}

static bool string_body(OctaveLexer *lexer, char quote, Str *text) {
    OctaveStringScan result = octave_string_body(source(lexer), lexer->cursor.pos, quote, text);
    advance(lexer, result.consumed);
    if (!result.error) return true;
    lex_error(lexer, result.error, lexer->cursor.line, lexer->cursor.column);
    return false;
}

static void lex_string(OctaveLexer *lexer, char quote) {
    OctaveTokenKind kind = quote == '"' ? OCTAVE_TOKEN_DqString : OCTAVE_TOKEN_SqString;
    OctaveTokenSpan span = octave_token_span(&lexer->cursor, lexer->source_len, kind);
    advance(lexer, 1);
    Str text = STR_INIT;
    if (!string_body(lexer, quote, &text)) {
        str_free(&text);
        return;
    }
    OctaveTokenSpan end = octave_token_span(&lexer->cursor, lexer->source_len, kind);
    span.end = end.end;
    span.after_line = end.after_line;
    span.after_col = end.after_col;
    lexer->feedback.looking_for_object_index = true;
    lexer->feedback.at_bos = false;
    push_token(lexer, span, text, true);
}

static void handle_op(OctaveLexer *lexer, const char *text, size_t len, bool bos) {
    OctaveTokenKind kind = !strcmp(text, ",") ? OCTAVE_TOKEN_Comma :
                           !strcmp(text, ";") ? OCTAVE_TOKEN_Semi : OCTAVE_TOKEN_Op;
    emit(lexer, kind, sv_from_cstr(text), len, true);
    lexer->feedback.looking_for_object_index = false;
    lexer->feedback.at_bos = bos;
    if (!strcmp(text, "<") && lexer->feedback.parsing_classdef_decl) {
        lexer->feedback.parsing_classdef_superclass = true;
        octave_lex_push_mode(&lexer->stacks, OCTAVE_LEX_FQ_IDENT);
    } else if (!strcmp(text, "&") && lexer->feedback.parsing_classdef_superclass) {
        octave_lex_push_mode(&lexer->stacks, OCTAVE_LEX_FQ_IDENT);
    }
}

static void handle_synthetic_sep(OctaveLexer *lexer, char c) {
    bool bos = !(octave_lex_matrix_spacing(&lexer->stacks) || octave_lex_index_front(&lexer->stacks));
    OctaveTokenKind kind = c == ',' ? OCTAVE_TOKEN_Comma : OCTAVE_TOKEN_Semi;
    push_token(lexer, octave_token_synthetic(&lexer->cursor, lexer->source_len, kind), str_from(sv_make(&c, 1)), true);
    lexer->feedback.looking_for_object_index = false;
    lexer->feedback.at_bos = bos;
}

static void handle_identifier(OctaveLexer *lexer, size_t len) {
    StrView word = sv_sub(source(lexer), lexer->cursor.pos, len);
    OctaveWord result = octave_lex_word(&lexer->feedback, &lexer->stacks, word, !lexer->token_count.count);
    OctaveTokenKind kind = result.kind == OCTAVE_WORD_FIELD ? OCTAVE_TOKEN_StructElt :
                           result.kind == OCTAVE_WORD_KEYWORD ? OCTAVE_TOKEN_Keyword : OCTAVE_TOKEN_Name;
    emit(lexer, kind, word, len, true);
    lexer->token.may_be_command = result.may_be_command;
}

static void handle_continuation(OctaveLexer *lexer, size_t len, bool matrix) {
    bool trailing_space = octave_continuation_scan(&lexer->cursor, source(lexer), lexer->source_len, len,
                                                   lexer->comment_sink, lexer->comment_context);
    if (trailing_space || matrix) mark_prev_trailing_space(lexer);
}

static Str without_spaces(StrView text) {
    Str result = STR_INIT;
    for (size_t i = 0; i < text.len; ++i)
        if (!octave_space_tab(text.ptr[i])) str_push(&result, text.ptr[i]);
    return result;
}

static bool path_contains_keyword(StrView path) {
    StrView part;
    while (sv_split_next(&path, '.', &part))
        if (octave_reserved_keyword(part)) return true;
    return false;
}

static void step_fq_ident(OctaveLexer *lexer);
static void step_command(OctaveLexer *lexer);

static void step_inner(OctaveLexer *lexer) {
    char pending = octave_lex_take_pending(&lexer->stacks);
    if (pending) {
        handle_synthetic_sep(lexer, pending);
        return;
    }
    if (octave_lex_mode(&lexer->stacks) == OCTAVE_LEX_COMMAND) {
        step_command(lexer);
        return;
    }
    if (octave_lex_mode(&lexer->stacks) == OCTAVE_LEX_FQ_IDENT) {
        step_fq_ident(lexer);
        return;
    }
    if (lexer->cursor.pos >= lexer->source.len) {
        OctaveTokenSpan span = octave_token_span(&lexer->cursor, lexer->source_len, OCTAVE_TOKEN_Eof);
        lexer->token = (OctaveLexToken){
            .kind = span.kind, .begin = span.begin, .end = span.end, .line = span.line, .col = span.col,
            .after_line = span.after_line, .after_col = span.after_col,
        };
        lexer->emitted = true;
        return;
    }
    const bool matrix = octave_lex_mode(&lexer->stacks) == OCTAVE_LEX_MATRIX;
    const char c = lexer->source.ptr[lexer->cursor.pos];

    // Comments win over whitespace.
    bool trailing_space = false;
    if (octave_comments_scan(&lexer->cursor, source(lexer), lexer->source_len, lexer->stacks.pending.len != 0,
                             lexer->comment_sink, lexer->comment_context, &trailing_space)) {
        if (trailing_space) mark_prev_trailing_space(lexer);
        lexer->feedback.at_bos = true;
        return;
    }
    if (octave_space_tab(c)) {
        size_t q = lexer->cursor.pos;
        while (octave_space_tab(byte_at(lexer, q))) q++;
        advance(lexer, q - lexer->cursor.pos);
        mark_prev_trailing_space(lexer);
        return;
    }
    const size_t nl = octave_newline_len(source(lexer), lexer->cursor.pos);
    if (nl) {
        if (matrix) {
            advance(lexer, nl);
            if (octave_lex_nest(&lexer->stacks) == OCTAVE_NEST_PAREN) return;
            if (!(prev_is(lexer, ";") || prev_is(lexer, "[") || prev_is(lexer, "{"))) octave_lex_unput(&lexer->stacks, ';');
            return;
        }
        if (octave_lex_nest(&lexer->stacks) == OCTAVE_NEST_PAREN) {
            advance(lexer, nl);
            lexer->feedback.at_bos = false;
            return;
        }
        if (octave_lex_nest(&lexer->stacks) == OCTAVE_NEST_NONE || octave_lex_nest(&lexer->stacks) == OCTAVE_NEST_ANON_BODY) {
            emit(lexer, OCTAVE_TOKEN_Newline, SV_LIT("\n"), nl, false);
            lexer->feedback.at_bos = true;
            return;
        }
        advance(lexer, nl);
        lex_error(lexer, "unexpected internal lexer error", lexer->cursor.line, lexer->cursor.column);
        return;
    }
    const size_t cl = octave_continuation_at(source(lexer), lexer->cursor.pos);
    if (cl) {
        handle_continuation(lexer, cl, matrix);
        return;
    }
    if (matrix && (c == ']' || c == '}')) {
        octave_lex_pop_index(&lexer->stacks);
        lexer->feedback.looking_for_object_index = true;
        lexer->feedback.at_bos = false;
        octave_lex_pop_nest(&lexer->stacks);
        octave_lex_pop_mode(&lexer->stacks);
        emit(lexer, OCTAVE_TOKEN_Op, sv_make(&c, 1), 1, true);
        return;
    }

    // Numbers, identifiers and the other word-like patterns.
    const size_t numlen = octave_number_len(source(lexer), lexer->cursor.pos);
    if (numlen) {
        // `.5` competes with the '.' operators; the number is longer.
        if (prev_may_be_command(lexer) && space_follows_prev(lexer)) {
            begin_command(lexer);
            return;
        }
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        emit(lexer, OCTAVE_TOKEN_Number, sv_sub(source(lexer), lexer->cursor.pos, numlen), numlen, true);
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = false;
        return;
    }
    if (octave_ident_start(c)) {
        const size_t id = octave_ident_len(source(lexer), lexer->cursor.pos);
        const size_t sup = octave_superclass_ref_len(source(lexer), lexer->cursor.pos);
        size_t getset = 0;
        StrView rest = sv_tail(source(lexer), lexer->cursor.pos);
        if (sv_starts_with(rest, SV_LIT("get")) || sv_starts_with(rest, SV_LIT("set"))) {
            size_t q = lexer->cursor.pos + 3;
            while (octave_space_tab(byte_at(lexer, q))) q++;
            if (byte_at(lexer, q) == '(') getset = q + 1 - lexer->cursor.pos;
        }
        if (sup > id && sup >= getset) {
            if (prev_may_be_command(lexer)) {
                begin_command(lexer);
                return;
            }
            StrView raw = sv_sub(source(lexer), lexer->cursor.pos, sup);
            if (lexer->feedback.at_bos) {
                size_t at_or_dot = sv_find_any(raw, "@.", 0);
                size_t space = sv_find_any(raw, " \t", 0);
                if (space != SV_NPOS && space < at_or_dot) {
                    handle_identifier(lexer, space);
                    bump(lexer, space);
                    return;
                }
            }
            lexer->feedback.looking_for_object_index = true;
            lexer->feedback.at_bos = false;
            Str clean = without_spaces(raw);
            StrView name = str_view(&clean);
            size_t at = sv_find_char(name, '@', 0);
            if (octave_reserved_keyword(sv_sub(name, 0, at)) ||
                (at != SV_NPOS && path_contains_keyword(sv_tail(name, at + 1)))) {
                str_free(&clean);
                advance(lexer, sup);
                lex_error(lexer, "method, class, and package names may not be keywords", lexer->cursor.line, lexer->cursor.column);
                return;
            }
            emit(lexer, OCTAVE_TOKEN_SuperclassRef, name, sup, true);
            str_free(&clean);
            bump(lexer, sup);  // handle_superclass_identifier counts the text twice
            return;
        }
        // HANDLE_IDENTIFIER
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        if (!lexer->feedback.looking_at_decl_list && prev_may_be_command(lexer)) {
            begin_command(lexer);
            return;
        }
        if (getset > id) lexer->feedback.maybe_classdef_get_set_method = false;
        handle_identifier(lexer, id);
        if (getset > id) bump(lexer, 3);  // the (set|get){S}*\( rule counts "get" twice
        return;
    }
    if (c == '?') {
        size_t q = lexer->cursor.pos + 1;
        while (octave_space_tab(byte_at(lexer, q))) q++;
        const size_t fq = octave_qualified_ident_len(source(lexer), q);
        if (fq) {
            if (prev_may_be_command(lexer) && space_follows_prev(lexer)) {
                begin_command(lexer);
                return;
            }
            Str cls = without_spaces(sv_sub(source(lexer), q, fq));
            if (path_contains_keyword(str_view(&cls))) {
                str_free(&cls);
                advance(lexer, q + fq - lexer->cursor.pos);
                lex_error(lexer, "class and package names may not be keywords", lexer->cursor.line, lexer->cursor.column);
                return;
            }
            lexer->feedback.looking_for_object_index = true;
            const size_t len = q + fq - lexer->cursor.pos;
            emit(lexer, OCTAVE_TOKEN_MetaQuery, str_view(&cls), len, true);
            str_free(&cls);
            bump(lexer, len);  // make_meta_identifier_token counts the text again
            return;
        }
    }
    if (c == '@') {
        size_t q = lexer->cursor.pos + 1;
        while (octave_space_tab(byte_at(lexer, q))) q++;
        const size_t fq = octave_qualified_ident_len(source(lexer), q);
        if (prev_may_be_command(lexer) && space_follows_prev(lexer)) {
            begin_command(lexer);
            return;
        }
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        lexer->feedback.at_bos = false;
        if (!fq) {
            lexer->feedback.looking_at_function_handle++;
            lexer->feedback.looking_for_object_index = false;
            emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("@"), 1, true);
            return;
        }
        Str name = without_spaces(sv_sub(source(lexer), q, fq));
        if (octave_reserved_keyword(str_view(&name))) {
            str_free(&name);
            advance(lexer, q + fq - lexer->cursor.pos);
            lex_error(lexer, "function handles may not refer to keywords", lexer->cursor.line, lexer->cursor.column);
            return;
        }
        lexer->feedback.looking_for_object_index = true;
        emit(lexer, OCTAVE_TOKEN_FcnHandle, str_view(&name), q + fq - lexer->cursor.pos, true);
        str_free(&name);
        return;
    }
    if (c == '\'') {
        if (prev_may_be_command(lexer) && space_follows_prev(lexer)) {
            begin_command(lexer);
            return;
        }
        bool string = false;
        if (lexer->feedback.at_bos) {
            string = true;
        } else if (octave_lex_matrix_spacing(&lexer->stacks)) {
            if (space_follows_prev(lexer)) {
                if (prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is_binop(lexer)) {
                    string = true;
                } else {
                    octave_lex_unput(&lexer->stacks, ',');
                    return;
                }
            } else {
                string = prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is_binop(lexer) || prev_is_keyword(lexer);
            }
        } else {
            const OctaveLexToken *p = last_token(lexer);
            string = !p || prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is(lexer, "(") ||
                     prev_is_binop(lexer) || prev_is_keyword(lexer);
        }
        if (string) {
            lex_string(lexer, '\'');
        } else {
            emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("'"), 1, true);  // HERMITIAN: handle_token only, no flags change
        }
        return;
    }
    if (c == '"') {
        if (prev_may_be_command(lexer) && space_follows_prev(lexer)) {
            begin_command(lexer);
            return;
        }
        if (octave_lex_matrix_spacing(&lexer->stacks) && space_follows_prev(lexer) &&
            !(prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is_binop(lexer))) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        lex_string(lexer, '"');
        return;
    }
    if (c == '[') {
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        octave_lex_push_nest(&lexer->stacks, OCTAVE_NEST_BRACKET);
        octave_lex_push_index(&lexer->stacks, false);
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = false;
        if (lexer->feedback.defining_fcn && !(octave_lex_has_function_name(&lexer->stacks)))
            lexer->feedback.looking_at_return_list = true;
        octave_lex_push_mode(&lexer->stacks, OCTAVE_LEX_MATRIX);
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("["), 1, true);
        return;
    }
    if (c == ']') {
        octave_lex_pop_nest(&lexer->stacks);
        octave_lex_pop_index(&lexer->stacks);
        lexer->feedback.looking_for_object_index = true;
        lexer->feedback.at_bos = false;
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("]"), 1, true);
        return;
    }
    if (c == '(') {
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        octave_lex_push_index(&lexer->stacks, lexer->feedback.looking_for_object_index);
        lexer->feedback.looking_at_indirect_ref = false;
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = false;
        octave_lex_push_nest(&lexer->stacks, OCTAVE_NEST_PAREN);
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("("), 1, true);
        return;
    }
    if (c == ')') {
        octave_lex_pop_nest(&lexer->stacks);
        octave_lex_pop_index(&lexer->stacks);
        lexer->feedback.looking_for_object_index = true;
        lexer->feedback.at_bos = false;
        if (lexer->feedback.looking_at_anon_fcn_args) {
            lexer->feedback.looking_at_anon_fcn_args = false;
            octave_lex_push_nest(&lexer->stacks, OCTAVE_NEST_ANON_BODY);
        }
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT(")"), 1, true);
        return;
    }
    if (c == '{') {
        if (needs_comma_before(lexer)) {
            octave_lex_unput(&lexer->stacks, ',');
            return;
        }
        octave_lex_push_nest(&lexer->stacks, OCTAVE_NEST_BRACE);
        octave_lex_push_index(&lexer->stacks, lexer->feedback.looking_for_object_index);
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = false;
        octave_lex_push_mode(&lexer->stacks, OCTAVE_LEX_MATRIX);
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("{"), 1, true);
        return;
    }
    if (c == '}') {
        octave_lex_pop_index(&lexer->stacks);
        lexer->feedback.looking_for_object_index = true;
        lexer->feedback.at_bos = false;
        octave_lex_pop_nest(&lexer->stacks);
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("}"), 1, true);
        return;
    }

    const OctaveOperatorStep step = octave_operator_step(source(lexer), lexer->cursor.pos, prev_may_be_command(lexer),
                                                         space_follows_prev(lexer), octave_lex_matrix_spacing(&lexer->stacks),
                                                         prev_is(lexer, "[") || prev_is(lexer, "{") || prev_is_binop(lexer));
    switch (step.action) {
    case OCTAVE_OPERATOR_ERROR:
        advance(lexer, 1);
        lex_error(lexer, "invalid character", lexer->cursor.line, lexer->cursor.column);
        return;
    case OCTAVE_OPERATOR_COMMAND:
        begin_command(lexer);
        return;
    case OCTAVE_OPERATOR_COMMA:
        octave_lex_unput(&lexer->stacks, ',');
        return;
    case OCTAVE_OPERATOR_SEPARATOR:
        handle_op(lexer, step.spelling, step.len, !(octave_lex_matrix_spacing(&lexer->stacks) || octave_lex_index_front(&lexer->stacks)));
        return;
    case OCTAVE_OPERATOR_DOT:
        emit(lexer, OCTAVE_TOKEN_Op, SV_LIT("."), 1, true);
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = false;
        return;
    case OCTAVE_OPERATOR_EMIT:
        handle_op(lexer, step.spelling, step.len, false);
        return;
    }
}

static void step_fq_ident(OctaveLexer *lexer) {
    const size_t fq = octave_qualified_ident_len(source(lexer), lexer->cursor.pos);
    if (fq) {
        octave_lex_pop_mode(&lexer->stacks);
        Str id = without_spaces(sv_sub(source(lexer), lexer->cursor.pos, fq));
        if (path_contains_keyword(str_view(&id))) {
            str_free(&id);
            advance(lexer, fq);
            lex_error(lexer, "function, method, class, and package names may not be keywords", lexer->cursor.line, lexer->cursor.column);
            return;
        }
        lexer->feedback.looking_for_object_index = true;
        emit(lexer, OCTAVE_TOKEN_FqIdent, str_view(&id), fq, true);
        str_free(&id);
        bump(lexer, fq);  // make_fq_identifier_token counts the text again
        return;
    }
    if (octave_space_tab(byte_at(lexer, lexer->cursor.pos))) {
        size_t q = lexer->cursor.pos;
        while (octave_space_tab(byte_at(lexer, q))) q++;
        advance(lexer, q - lexer->cursor.pos);
        mark_prev_trailing_space(lexer);
        return;
    }
    const size_t cl = octave_continuation_at(source(lexer), lexer->cursor.pos);
    if (cl) {
        advance(lexer, cl);
        return;
    }
    octave_lex_pop_mode(&lexer->stacks);
}

static void step_command(OctaveLexer *lexer) {
    const OctaveCommandStep step = octave_command_step(source(lexer), lexer->cursor.pos, lexer->command.depth, lexer->command.text.len != 0);
    switch (step.action) {
    case OCTAVE_COMMAND_FINISH:
        finish_command_arg(lexer);
        return;
    case OCTAVE_COMMAND_CONTINUE:
        handle_continuation(lexer, step.len, false);
        return;
    case OCTAVE_COMMAND_COMMENT:
    case OCTAVE_COMMAND_LINE_END:
        if (step.action == OCTAVE_COMMAND_COMMENT) {
            const size_t begin = lexer->cursor.pos;
            const int line = lexer->cursor.line - 1;
            advance(lexer, step.len);
            lexer->comment_sink(lexer->comment_context, octave_comment_span(&lexer->cursor, lexer->source_len, begin, lexer->cursor.pos, line,
                                                  false, false, false));
        }
        lexer->feedback.looking_for_object_index = false;
        octave_lex_pop_mode(&lexer->stacks);
        lexer->feedback.at_bos = true;
        if (lexer->cursor.pos < lexer->source.len) emit(lexer, OCTAVE_TOKEN_Newline, SV_LIT("\n"), octave_newline_len(source(lexer), lexer->cursor.pos), false);
        return;
    case OCTAVE_COMMAND_SEPARATOR: {
        const char separator = byte_at(lexer, lexer->cursor.pos);
        lexer->feedback.looking_for_object_index = false;
        lexer->feedback.at_bos = true;
        octave_lex_pop_mode(&lexer->stacks);
        emit(lexer, separator == ',' ? OCTAVE_TOKEN_Comma : OCTAVE_TOKEN_Semi, sv_make(&separator, 1), 1, true);
        return;
    }
    case OCTAVE_COMMAND_STRING: {
        octave_command_arg_start(&lexer->command, &lexer->cursor, lexer->source_len);
        const char quote = byte_at(lexer, lexer->cursor.pos);
        advance(lexer, 1);
        Str text = STR_INIT;
        if (string_body(lexer, quote, &text)) str_append(&lexer->command.text, str_view(&text));
        str_free(&text);
        return;
    }
    case OCTAVE_COMMAND_SKIP:
        advance(lexer, step.len);
        return;
    case OCTAVE_COMMAND_APPEND:
        lexer->command.depth += step.depth_delta;
        cmd_append(lexer, step.len);
        return;
    }
}

OctaveLexToken octave_lexer_next(OctaveLexer *lexer, OctaveLexToken *previous) {
    lexer->previous = previous;
    do {
        step_inner(lexer);
    } while (!lexer->emitted);
    OctaveLexToken token = lexer->token;
    lexer->token = (OctaveLexToken){0};
    lexer->emitted = false;
    lexer->previous = NULL;
    return token;
}
