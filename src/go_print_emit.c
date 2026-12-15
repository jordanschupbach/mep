// Go printer emission state. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_print_emit.h"

enum { GO_PRINT_MAX_DEPTH = 4000 };

void go_print_emitter_init(GoPrintEmitter *emitter, unsigned mode, int tab_width, int indent,
                           const int *lines, size_t count, int source_size, GoPrintSizeCache *sizes, int depth) {
    *emitter = (GoPrintEmitter){
        .mode = mode, .tab_width = tab_width, .lines = lines, .line_count = count, .source_size = source_size,
        .sizes = sizes, .depth = depth,
    };
    go_print_buffer_init(&emitter->buffer, indent);
}

void go_print_emitter_free(GoPrintEmitter *emitter) {
    go_ast_storage_free(emitter->scratch);
    go_print_comments_free(&emitter->comments);
    go_print_buffer_free(&emitter->buffer);
    emitter->scratch = NULL;
}

bool go_print_enter(GoPrintEmitter *emitter) {
    return ++emitter->depth <= GO_PRINT_MAX_DEPTH;
}

void go_print_leave(GoPrintEmitter *emitter) {
    --emitter->depth;
}

void go_print_begin_node(GoPrintEmitter *emitter, GoAstNode *node) {
    const GoAstFile *file = go_ast_node_kind(node) == GO_AST_File ? node : NULL;
    go_print_comments_init(&emitter->comments, file ? &file->Comments : NULL,
                           emitter->lines, emitter->line_count, emitter->source_size);
    go_print_item_mode(emitter, 0);
}

GoSourcePosition go_print_position(const GoPrintEmitter *emitter, GoAstPos pos) {
    return go_line_position_bounded(emitter->lines, emitter->line_count, emitter->source_size, pos);
}

void go_print_set_pos(GoPrintEmitter *emitter, GoAstPos pos) {
    if (pos) {
        GoSourcePosition source = go_print_position(emitter, pos);
        emitter->buffer.pos = (GoPrintPosition){source.offset, source.line, source.column};
    }
}

void go_print_record_line(GoPrintEmitter *emitter, int *line) {
    emitter->line_to_record = line;
}

bool go_print_emitter_comment_before(const GoPrintEmitter *emitter, GoPrintPosition next) {
    return go_print_comment_before(&emitter->comments, next, emitter->style.implied_semi);
}

int go_print_emitter_comment_size(const GoPrintEmitter *emitter, GoPrintPosition next) {
    return go_print_comment_size(&emitter->comments, next, emitter->style.implied_semi);
}

void go_print_emitter_set_comment(GoPrintEmitter *emitter, GoAstCommentGroup *group) {
    go_print_set_comment(&emitter->comments, &emitter->buffer, group, emitter->style);
}

void go_print_emitter_line_comment(GoPrintEmitter *emitter, StrView text) {
    go_print_set_line_comment(&emitter->comments, &emitter->buffer, text, emitter->style);
}

static void record_previous_open(GoPrintEmitter *emitter) {
    GoToken token = emitter->style.last_token;
    if (token == GO_TOK_ILLEGAL) return;
    emitter->style.previous_open = token == GO_TOK_LPAREN || token == GO_TOK_LBRACK ? token : GO_TOK_ILLEGAL;
}

static void emit(GoPrintEmitter *emitter, StrView text, bool literal, bool implied_semi) {
    GoPrintBuffer *buffer = &emitter->buffer;
    GoPrintPosition next = buffer->pos;
    GoPrintBreaks breaks = go_print_emitter_flush(emitter, next, emitter->style.last_token);
    if (!emitter->style.implied_semi) {
        int lines = next.line - buffer->pos.line;
        if (lines > GO_PRINT_MAX_NEWLINES) lines = GO_PRINT_MAX_NEWLINES;
        if (breaks.wrote_newline && lines == GO_PRINT_MAX_NEWLINES) --lines;
        if (lines > 0) {
            go_print_write_byte(buffer, breaks.dropped_formfeed ? '\f' : '\n', lines);
            implied_semi = false;
        }
    }
    if (emitter->line_to_record) {
        *emitter->line_to_record = buffer->out.line;
        emitter->line_to_record = NULL;
    }
    go_print_write_string(buffer, next, text, literal);
    emitter->style.implied_semi = implied_semi;
}

void go_print_item_mode(GoPrintEmitter *emitter, int mode) {
    record_previous_open(emitter);
    emitter->style.mode ^= mode;
}

void go_print_item_space(GoPrintEmitter *emitter, unsigned char whitespace) {
    record_previous_open(emitter);
    if (whitespace == GO_PRINT_WS_IGNORE) return;
    go_print_queue_space(&emitter->buffer, whitespace);
    if (whitespace == GO_PRINT_WS_NEWLINE || whitespace == GO_PRINT_WS_FORMFEED) emitter->style.implied_semi = false;
    emitter->style.last_token = GO_TOK_ILLEGAL;
}

void go_print_item_ident(GoPrintEmitter *emitter, const GoAstIdent *ident) {
    record_previous_open(emitter);
    emitter->style.last_token = GO_TOK_IDENT;
    emit(emitter, str_view(&ident->Name.value_), false, true);
}

void go_print_item_literal(GoPrintEmitter *emitter, const GoAstBasicLit *literal, bool normalize) {
    Str text = {0};
    StrView original = str_view(&literal->Value.value_);
    record_previous_open(emitter);
    emitter->style.last_token = literal->Kind;
    if (normalize && (emitter->mode & GO_PRINT_NORMALIZE_NUMBERS) &&
        go_print_normalize_number(literal->Kind, original, &text)) {
        emit(emitter, str_view(&text), true, true);
    } else {
        emit(emitter, original, true, true);
    }
    str_free(&text);
}

static bool token_inserts_semi(GoToken token) {
    switch (token) {
        case GO_TOK_BREAK: case GO_TOK_CONTINUE: case GO_TOK_FALLTHROUGH: case GO_TOK_RETURN:
        case GO_TOK_INC: case GO_TOK_DEC: case GO_TOK_RPAREN: case GO_TOK_RBRACK: case GO_TOK_RBRACE:
            return true;
        default:
            return false;
    }
}

void go_print_item_token(GoPrintEmitter *emitter, GoToken token) {
    record_previous_open(emitter);
    const char *text = go_token_string(token);
    if (go_print_may_combine(emitter->style.last_token, text[0])) go_print_separate_tokens(&emitter->buffer);
    emitter->style.last_token = token;
    emit(emitter, sv_from_cstr(text), false, token_inserts_semi(token));
}

void go_print_item_text(GoPrintEmitter *emitter, StrView text) {
    record_previous_open(emitter);
    emitter->style.last_token = GO_TOK_STRING;
    emit(emitter, text, true, true);
}

int go_print_linebreak(GoPrintEmitter *emitter, int line, int minimum, unsigned char whitespace, bool new_section) {
    int count = line - emitter->buffer.pos.line;
    if (count > GO_PRINT_MAX_NEWLINES) count = GO_PRINT_MAX_NEWLINES;
    if (count < minimum) count = minimum;
    if (count <= 0) return 0;
    go_print_item_space(emitter, whitespace);
    int breaks = count;
    if (new_section) {
        go_print_item_space(emitter, GO_PRINT_WS_FORMFEED);
        --count;
        ++breaks;
    }
    for (; count > 0; --count) go_print_item_space(emitter, GO_PRINT_WS_NEWLINE);
    return breaks;
}

GoPrintBreaks go_print_emitter_flush(GoPrintEmitter *emitter, GoPrintPosition next, GoToken token) {
    return go_print_comments_flush(&emitter->comments, &emitter->buffer, next, token, emitter->style);
}

void go_print_emitter_finish(GoPrintEmitter *emitter, Str *out) {
    emitter->style.implied_semi = false;
    GoPrintPosition end = {GO_PRINT_INFINITY, GO_PRINT_INFINITY, 0};
    go_print_emitter_flush(emitter, end, GO_TOK_EOF_);
    go_print_buffer_finish(&emitter->buffer, emitter->mode, emitter->tab_width, out);
}
