// Crystal's lexer over the shared UTF-8 cursor and token scanners.
#include "crystal_syntax.h"
#include "crystal_lex_number.h"

StrView cr_join(Arena *a, const StrView *parts, size_t count) {
    size_t len = 0;
    for (size_t i = 0; i < count; i++) {
        if (parts[i].len >= SIZE_MAX - len)
            abort();
        len += parts[i].len;
    }
    char *p = arena_alloc(a, len + 1);
    size_t at = 0;
    for (size_t i = 0; i < count; i++)
        if (parts[i].len) {
            memcpy(p + at, parts[i].ptr, parts[i].len);
            at += parts[i].len;
        }
    p[at] = 0;
    return sv_make(p, len);
}
StrView cr_encode(Arena *a, uint32_t c) {
    char buf[4];
    size_t n = crystal_utf8_encode(c, buf);
    return cr_keep(a, sv_make(buf, n));
}
static void append(void *data, const char *p, size_t n) { str_append_n(data, p, n); }
StrView cr_char_inspect(Arena *a, uint32_t c) {
    Str s = STR_INIT;
    crystal_char_inspect(c, append, &s);
    return cr_take(a, &s);
}
StrView cr_string_inspect(Arena *a, StrView text) {
    Str s = STR_INIT;
    crystal_string_inspect(text.ptr, text.len, append, &s);
    return cr_take(a, &s);
}
StrView cr_value(Arena *a, CrToken t) {
    switch (t.vkind) {
    case CR_CHAR:
        return cr_encode(a, t.ch);
    case CR_STRING:
        return t.str;
    case CR_KEYWORD:
        return sv_from_cstr(crystal_keyword_name(t.kw));
    case CR_NONE:
        break;
    }
    return SV_LIT("");
}
StrView cr_spelling(Arena *a, CrToken t) {
    return t.vkind == CR_NONE ? sv_from_cstr(crystal_token_name(t.type)) : cr_value(a, t);
}
void cr_copy_token(CrToken *d, CrToken s) {
    d->type = s.type;
    d->vkind = s.vkind;
    d->str = s.str;
    d->doc = s.doc;
    d->ch = s.ch;
    d->line_number = s.line_number;
    d->column_number = s.column_number;
    d->has_doc = s.has_doc;
    d->kw = s.kw;
    d->number_kind = s.number_kind;
    d->delimiter_state = s.delimiter_state;
    d->macro_state = s.macro_state;
}
CrystalDelimiterState cr_delimiter(CrystalDelimiterKind kind, uint32_t nest, uint32_t end, bool escapes) {
    CrystalDelimiterState d;
    crystal_delimiter_init(&d, kind, nest, end, escapes);
    return d;
}
CrMacro cr_macro(void) {
    CrMacro m = {0};
    crystal_macro_lex_state_init(&m.state);
    m.delimiter_state = cr_delimiter(CRYSTAL_DELIMITER_STRING, 0, 0, true);
    return m;
}
void cr_fail(CrLexer *l, StrView message, int line, int column, int size) {
    if (!l->error.message.len)
        l->error = (CrError){cr_keep(l->arena, message), line, column, size};
}
static void fail(CrLexer *l, const char *message) {
    cr_fail(l, sv_from_cstr(message), l->cursor.line_number, l->cursor.column_number, 0);
}
static void number_error(CrLexer *l, StrView message, int start) {
    cr_fail(l, message, l->token.line_number, l->token.column_number, l->cursor.pos_ - start);
}
void cr_decode(CrLexer *l, int pos) {
    if (!crystal_lex_decode(&l->cursor, l->src.ptr, l->src.len, pos)) {
        Str msg = str_printf("Unexpected byte 0x%x at position %d, malformed UTF-8",
                             (unsigned)(unsigned char)l->src.ptr[pos], pos);
        cr_fail(l, str_view(&msg), 0, 0, 0);
        str_free(&msg);
        l->cursor.cur_ = 0;
        l->cursor.cur_width_ = 0;
    }
}
void cr_lexer_init(CrLexer *l, Arena *a, StrView src) {
    *l = (CrLexer){.arena = a,
                   .src = src,
                   .slash_is_regex = true,
                   .wants_symbol = true,
                   .wants_regex = true,
                   .comment_is_doc = true};
    l->token.type = CRYSTAL_TOK_EOF_;
    l->token.number_kind = CRYSTAL_NUM_I32;
    l->token.macro_state = cr_macro();
    l->token.delimiter_state = l->token.macro_state.delimiter_state;
    l->temp_token = l->token;
    crystal_lex_cursor_init(&l->cursor);
    cr_decode(l, 0);
}
uint32_t cr_advance_raw(void *data) {
    CrLexer *l = data;
    if (l->cursor.cur_width_ > 0)
        cr_decode(l, l->cursor.pos_ + l->cursor.cur_width_);
    return l->cursor.cur_;
}
uint32_t cr_next_char(CrLexer *l) {
    crystal_lex_column(&l->cursor, 1);
    return cr_advance_raw(l);
}
uint32_t cr_advance(void *data) { return cr_next_char(data); }
void cr_previous(CrLexer *l) {
    if (l->cursor.pos_)
        cr_decode(l, crystal_lex_previous(&l->cursor, l->src.ptr));
}
static uint32_t peek(void *data) { return cr_peek(data); }
static uint32_t current(void *data) {
    CrLexer *l = data;
    return l->cursor.cur_;
}
static int position(void *data) {
    CrLexer *l = data;
    return l->cursor.pos_;
}
static void column(void *data, int n) {
    CrLexer *l = data;
    crystal_lex_column(&l->cursor, n);
}
static void reset(CrLexer *l) {
    CrToken *t = &l->token;
    t->vkind = CR_NONE;
    t->str = SV_LIT("");
    t->line_number = l->cursor.line_number;
    t->column_number = l->cursor.column_number;
    t->has_location = false;
    t->passed_backslash_newline = false;
    t->invalid_escape = false;
    if (t->type != CRYSTAL_TOK_SPACE && t->type != CRYSTAL_TOK_NEWLINE) {
        t->has_doc = false;
        t->doc = SV_LIT("");
    }
    l->has_token_end_location = false;
}
CrLocation cr_token_end(CrLexer *l) {
    if (!l->has_token_end_location) {
        l->token_end_location = (CrLocation){l->cursor.line_number, l->cursor.column_number - 1};
        l->has_token_end_location = true;
    }
    return l->token_end_location;
}
static void set_str(CrLexer *l, StrView s) {
    l->token.str = s;
    l->token.vkind = CR_STRING;
}
static void raw(CrLexer *l, int start) {
    if (l->wants_raw)
        l->token.raw = cr_since(l, start);
}
static void unknown(CrLexer *l) {
    StrView s = cr_concat(l->arena, SV_LIT("unknown token: "), cr_char_inspect(l->arena, current(l)));
    cr_fail(l, s, l->cursor.line_number, l->cursor.column_number, 0);
}

static bool sequence(CrLexer *l, const char *s, bool columns) {
    while (*s) {
        if ((columns ? cr_next_char(l) : cr_advance_raw(l)) != (uint32_t)(unsigned char)*s++)
            return false;
    }
    return true;
}
static bool pragma(void *data) {
    CrLexer *l = data;
    CrystalLexCursor saved = l->cursor;
    if (!sequence(l, "<loc:", false)) {
        l->cursor = saved;
        return false;
    }
    cr_advance_raw(l);
    static const CrystalLocOps ops = {current, cr_advance_raw, cr_advance, position, column};
    CrystalLocPragma loc = crystal_scan_loc_pragma(current(l), &ops, l);
    if (loc.error)
        fail(l, loc.error);
    else if (crystal_lex_apply_location(&l->cursor, loc)) {
        l->token.line_number = l->cursor.line_number;
        l->token.column_number = l->cursor.column_number;
    }
    return true;
}
static void capture(void *data, int start) {
    CrLexer *l = data;
    if (!l->comment_sink)
        return;
    StrView text = sv_sub(l->src, (size_t)start, SV_NPOS);
    text.len = crystal_comment_line_length(text.ptr, text.len);
    arena_push(l->arena, l->comment_sink, text);
}
static void skip_comment(void *data) { crystal_scan_to_char(current(data), '\n', cr_advance_raw, data); }
static void doc(void *data) {
    CrLexer *l = data;
    if (current(l) == ' ')
        cr_next_char(l);
    int start = position(l);
    skip_comment(l);
    StrView text = cr_since(l, start);
    l->token.doc = l->token.has_doc ? cr_concat(l->arena, l->token.doc, SV_LIT("\n"), text) : text;
    l->token.has_doc = true;
}
static void comment(void *data, int start) {
    CrLexer *l = data;
    skip_comment(l);
    l->token.type = CRYSTAL_TOK_COMMENT;
    set_str(l, cr_since(l, start));
}
static uint32_t space_advance(void *data, bool columns) { return columns ? cr_next_char(data) : cr_advance_raw(data); }
static void newline(void *data, bool continuation) {
    CrLexer *l = data;
    crystal_lex_line(&l->cursor, continuation ? 1 : -1);
    if (continuation)
        l->token.passed_backslash_newline = true;
    else {
        l->token.has_doc = false;
        l->token.doc = SV_LIT("");
    }
}
static void whitespace(CrLexer *l) {
    static const CrystalSpaceOps ops = {space_advance, newline};
    bool continued = current(l) == '\\';
    CrystalLexLineAction action = crystal_lex_line_token(&l->cursor, cr_advance, l);
    if (action == CRYSTAL_LEX_LINE_INVALID_ESCAPE) {
        unknown(l);
        return;
    }
    if (action == CRYSTAL_LEX_LINE_INVALID_CR) {
        fail(l, continued ? "expecting '\\n' after '\\r'" : "expected '\\n' after '\\r'");
        return;
    }
    if (action == CRYSTAL_LEX_LINE_BREAK) {
        l->token.type = CRYSTAL_TOK_NEWLINE;
        if (!l->heredocs.len && !l->count_whitespace &&
            crystal_scan_newlines(current(l), &ops, l) == CRYSTAL_SPACE_BARE_CR)
            fail(l, "expected '\\n' after '\\r'");
    } else {
        if (action == CRYSTAL_LEX_LINE_CONTINUED)
            l->token.passed_backslash_newline = true;
        int start = position(l);
        cr_next_char(l);
        l->token.type = CRYSTAL_TOK_SPACE;
        CrystalSpaceResult r = crystal_scan_space(current(l), &ops, l);
        if (r == CRYSTAL_SPACE_UNKNOWN)
            unknown(l);
        if (r == CRYSTAL_SPACE_CONTINUATION_CR)
            fail(l, "expecting '\\n' after '\\r'");
        if (l->count_whitespace)
            set_str(l, cr_since(l, start));
    }
}
static void number(CrLexer *l, int start, bool negative) {
    l->token.type = CRYSTAL_TOK_NUMBER;
    static const CrystalNumberCursor ops = {cr_advance, peek, current, position};
    CrystalNumberBody body = {0};
    const char *error = crystal_scan_number_body(start, &ops, l, &body);
    if (error) {
        if (body.suffix_error)
            fail(l, error);
        else
            number_error(l, sv_from_cstr(error), start);
        return;
    }
    raw(l, start);
    int end = position(l) - body.suffix_size;
    StrView input = cr_range(l, body.after_prefix, end), literal = cr_range(l, start, end);
    Str value = STR_INIT;
    int digits;
    bool has = crystal_number_normalize(&body, input, l->src.ptr[start], &value, &digits);
    if (has)
        set_str(l, cr_take(l->arena, &value));
    str_free(&value);
    CrystalNumberType t = crystal_number_type(&body, digits, l->token.str.ptr, l->token.str.len, negative, has);
    l->token.number_kind = t.kind;
    if (t.invalid_decimal_suffix) {
        number_error(l,
                     cr_concat(l->arena, SV_LIT("Invalid suffix "), sv_from_cstr(crystal_number_kind_name(t.kind)),
                               SV_LIT(" for decimal number")),
                     start);
    } else if (t.negative_unsigned) {
        number_error(l,
                     cr_concat(l->arena, SV_LIT("Invalid negative value "), literal, SV_LIT(" for "),
                               sv_from_cstr(t.bounds_type)),
                     start);
    } else if (t.bounds_type) {
        StrView msg = cr_concat(l->arena, literal, SV_LIT(" doesn't fit in an "), sv_from_cstr(t.bounds_type));
        if (t.alternative)
            msg = cr_concat(l->arena, msg, SV_LIT(", try using the suffix "), sv_from_cstr(t.alternative));
        number_error(l, msg, start);
    } else if (t.unsigned_warning) {
        Str msg = str_printf("%d:%d: ", l->token.line_number, l->token.column_number);
        str_append(&msg, literal);
        str_append_cstr(&msg, " doesn't fit in an Int64, try using the suffix u64 or i128");
        arena_push(l->arena, &l->warnings, cr_take(l->arena, &msg));
    }
}
static void symbol_line(void *data) {
    CrLexer *l = data;
    crystal_lex_line(&l->cursor, -1);
}
static void symbol(CrLexer *l) {
    uint32_t c = current(l);
    bool invalid = false;
    const char *spelling = crystal_operator_symbol(c, cr_advance, l, &invalid);
    if (spelling) {
        l->token.type = CRYSTAL_TOK_SYMBOL;
        set_str(l, sv_from_cstr(spelling));
        if (l->wants_raw)
            l->token.raw = cr_concat(l->arena, SV_LIT(":"), l->token.str);
    } else if (invalid)
        unknown(l);
    else if (c == ':') {
        cr_next_char(l);
        l->token.type = CRYSTAL_TOK_OP_COLON_COLON;
    } else if (c == '"') {
        int line = l->cursor.line_number, col = l->cursor.column_number, start = position(l) + 1;
        static const CrystalLiteralEscapeOps ops = {cr_advance, peek, current, symbol_line};
        Str text = STR_INIT;
        bool unterminated;
        const char *error = crystal_quoted_symbol(&ops, l, append, &text, &unterminated);
        if (error) {
            if (unterminated)
                cr_fail(l, sv_from_cstr(error), line, col, 0);
            else
                fail(l, error);
            str_free(&text);
            return;
        }
        l->token.type = CRYSTAL_TOK_SYMBOL;
        set_str(l, cr_take(l->arena, &text));
        cr_next_char(l);
        raw(l, start - 2);
    } else if (crystal_ident_start(c)) {
        int start = position(l);
        crystal_ident_run(cr_next_char(l), cr_advance, l);
        if (crystal_ident_suffix(current(l), cr_peek(l), true))
            cr_next_char(l);
        l->token.type = CRYSTAL_TOK_SYMBOL;
        set_str(l, cr_since(l, start));
        raw(l, start - 1);
    } else
        l->token.type = CRYSTAL_TOK_OP_COLON;
}
static uint32_t const_peek(const void *data) { return cr_peek(data); }
static int const_position(const void *data) {
    const CrLexer *l = data;
    return l->cursor.pos_;
}
static uint32_t heredoc_advance(void *data, bool check) {
    (void)check;
    return cr_next_char(data);
}
static bool heredoc_start(CrLexer *l, bool probe, CrystalDelimiterState *out) {
    static const CrystalMacroCursorOps ops = {heredoc_advance, const_peek};
    CrystalHeredocStart result = {0};
    const char *error = crystal_heredoc_start(probe, current(l), &ops, const_position, l, &result);
    if (error) {
        if (!probe)
            fail(l, error);
        return false;
    }
    *out = cr_delimiter(CRYSTAL_DELIMITER_HEREDOC, 0, 0, result.escapes);
    out->heredoc = cr_range(l, result.start, result.end);
    return true;
}
static void scan_operator(CrLexer *l, CrystalLexDispatch dispatch, int start) {
    int line = l->cursor.line_number, col = l->cursor.column_number;
    if (dispatch == CRYSTAL_LEX_SIGN)
        l->token.start = start;
    CrystalOperatorToken op = crystal_scan_operator(dispatch, current(l), l->wants_def_or_macro_name, l->slash_is_regex,
                                                    l->wants_regex, l->wants_symbol, cr_advance, peek, l);
    switch (op.action) {
    case CRYSTAL_OPERATOR_DIRECT:
        l->token.type = op.kind;
        break;
    case CRYSTAL_OPERATOR_OPEN_HEREDOC:
        if (heredoc_start(l, false, &l->token.delimiter_state)) {
            l->token.type = CRYSTAL_TOK_DELIMITER_START;
            raw(l, start);
        }
        break;
    case CRYSTAL_OPERATOR_OPEN_REGEX:
        l->token.type = CRYSTAL_TOK_DELIMITER_START;
        l->token.delimiter_state = cr_delimiter(CRYSTAL_DELIMITER_REGEX, '/', '/', true);
        raw(l, start);
        break;
    case CRYSTAL_OPERATOR_OPEN_SYMBOL:
        symbol(l);
        break;
    case CRYSTAL_OPERATOR_SCAN_SIGNED:
        number(l, start, op.negative);
        break;
    case CRYSTAL_OPERATOR_ERROR:
        if (op.at_start)
            cr_fail(l, sv_from_cstr(op.error), line, col, 0);
        else
            fail(l, op.error);
        break;
    }
}
CrToken *cr_next(CrLexer *l) {
    CrToken *t = &l->token;
    if (l->error.message.len) {
        t->type = CRYSTAL_TOK_EOF_;
        return t;
    }
    l->comment_is_doc = crystal_comment_doc_position(t->type, l->comment_is_doc);
    reset(l);
    static const CrystalLexCommentOps comments = {current, position, pragma, capture, doc, skip_comment, comment};
    if (crystal_scan_comments(l->doc_enabled, l->comment_is_doc, l->comments_enabled, &comments, l))
        return t;
    int start = position(l);
    bool reset_regex = true;
    CrystalLexDispatch dispatch = crystal_lex_dispatch(current(l));
    switch (dispatch) {
    case CRYSTAL_LEX_EOF:
        t->type = CRYSTAL_TOK_EOF_;
        break;
    case CRYSTAL_LEX_SPACE:
    case CRYSTAL_LEX_CONTINUATION:
    case CRYSTAL_LEX_NEWLINE:
    case CRYSTAL_LEX_CR:
        whitespace(l);
        reset_regex = false;
        break;
    case CRYSTAL_LEX_FIXED:
    case CRYSTAL_LEX_SIGN:
    case CRYSTAL_LEX_SLASH:
    case CRYSTAL_LEX_COLON:
        scan_operator(l, dispatch, start);
        break;
    case CRYSTAL_LEX_PERCENT:
    case CRYSTAL_LEX_BACKTICK:
    case CRYSTAL_LEX_STRING: {
        CrystalQuoteToken q = crystal_scan_quote(current(l), l->wants_def_or_macro_name, cr_advance, peek, l);
        t->type = q.kind;
        if (t->type == CRYSTAL_TOK_DELIMITER_START) {
            t->delimiter_state = cr_delimiter(q.delimiter, q.open, q.close, q.escapes);
            raw(l, start);
        } else if (t->type == CRYSTAL_TOK_SYMBOL_ARRAY_START || t->type == CRYSTAL_TOK_STRING_ARRAY_START) {
            if (l->wants_raw)
                t->raw = cr_concat(l->arena, SV_LIT("%"), cr_encode(l->arena, q.prefix), cr_encode(l->arena, q.open));
            t->delimiter_state = cr_delimiter(q.delimiter, q.open, q.close, true);
        }
        break;
    }
    case CRYSTAL_LEX_SEMICOLON:
        reset_regex = false;
        cr_next_char(l);
        t->type = CRYSTAL_TOK_OP_SEMICOLON;
        break;
    case CRYSTAL_LEX_CHAR: {
        int line = l->cursor.line_number, col = l->cursor.column_number;
        CrystalCharLiteral c = crystal_char_literal(cr_advance, peek, l);
        if (c.invalid_escape)
            cr_fail(l,
                    cr_concat(l->arena, SV_LIT("invalid char escape sequence '\\"),
                              cr_encode(l->arena, c.invalid_escape), SV_LIT("'")),
                    line, col, 0);
        if (c.error) {
            if (c.at_open)
                cr_fail(l, sv_from_cstr(c.error), line, col, 0);
            else
                fail(l, c.error);
        }
        t->type = CRYSTAL_TOK_CHAR;
        t->vkind = CR_CHAR;
        t->ch = c.value;
        raw(l, start);
        break;
    }
    case CRYSTAL_LEX_AT:
    case CRYSTAL_LEX_DOLLAR: {
        CrystalSigilToken s = crystal_scan_sigil(current(l), start, cr_advance, position, l);
        if (s.invalid)
            unknown(l);
        t->type = s.kind;
        if (s.has_value)
            set_str(l, cr_since(l, s.value_start));
        break;
    }
    case CRYSTAL_LEX_NUMBER:
        number(l, start, false);
        break;
    case CRYSTAL_LEX_KEYWORD_OR_IDENT:
    case CRYSTAL_LEX_CONST:
    case CRYSTAL_LEX_IDENT: {
        CrystalIdentifierToken id = crystal_scan_identifier(dispatch, l->src, &l->cursor, cr_advance, peek, l);
        t->type = id.kind;
        if (id.keyword != CRYSTAL_KW_None) {
            t->vkind = CR_KEYWORD;
            t->kw = id.keyword;
        }
        if (id.has_text)
            set_str(l, cr_since(l, start));
        if (id.keep_regex_flags)
            return t;
        break;
    }
    case CRYSTAL_LEX_UNKNOWN:
        unknown(l);
        break;
    }
    if (reset_regex) {
        l->wants_regex = true;
        l->slash_is_regex = false;
    }
    if (l->error.message.len)
        t->type = CRYSTAL_TOK_EOF_;
    else if (t->type == CRYSTAL_TOK_NEWLINE && l->on_newline)
        l->on_newline(l);
    return t;
}
CrToken *cr_next_no_symbol(CrLexer *l) {
    l->wants_symbol = false;
    cr_next(l);
    l->wants_symbol = true;
    return &l->token;
}
static CrystalTokenKind next_kind(void *data) { return cr_next(data)->type; }
void cr_skip(CrLexer *l, CrystalLexSkipMode mode) { crystal_lex_skip_tokens(mode, l->token.type, next_kind, l); }
void cr_next_skip(CrLexer *l, CrystalLexSkipMode mode) {
    cr_next(l);
    cr_skip(l, mode);
}

static int cursor_column(void *data) {
    CrLexer *l = data;
    return l->cursor.column_number;
}
static bool end_heredoc(CrLexer *l, CrystalDelimiterState d) {
    static const CrystalHeredocOps ops = {cr_advance, peek, cursor_column};
    CrystalLexCursor saved = l->cursor;
    int indent;
    if (crystal_heredoc_end(d.heredoc.ptr, d.heredoc.len, current(l), &ops, l, &indent)) {
        l->token.type = CRYSTAL_TOK_DELIMITER_END;
        d.heredoc_indent = indent;
        l->token.delimiter_state = d;
        return true;
    }
    l->cursor = saved;
    l->token.column_number = saved.column_number;
    return false;
}
static bool string_end(void *data) {
    CrLexer *l = data;
    return end_heredoc(l, l->token.delimiter_state);
}
static void string_line(void *data) {
    CrLexer *l = data;
    crystal_lex_line(&l->cursor, 1);
    l->token.line_number = l->cursor.line_number;
}
static void string_newline(void *data) {
    CrLexer *l = data;
    string_line(l);
    l->token.column_number = l->cursor.column_number;
}
static void unterminated(CrLexer *l, CrystalDelimiterState d) {
    switch (d.delimiter_kind) {
    case CRYSTAL_DELIMITER_COMMAND:
        fail(l, "Unterminated command literal");
        break;
    case CRYSTAL_DELIMITER_REGEX:
        fail(l, "Unterminated regular expression");
        break;
    case CRYSTAL_DELIMITER_HEREDOC: {
        StrView msg = cr_concat(l->arena, SV_LIT("Unterminated heredoc: can't find \""), d.heredoc,
                                SV_LIT("\" anywhere before the end of file"));
        cr_fail(l, msg, l->cursor.line_number, l->cursor.column_number, 0);
        break;
    }
    case CRYSTAL_DELIMITER_STRING:
        fail(l, "Unterminated string literal");
        break;
    default:
        fail(l, "unreachable");
        break;
    }
}
CrToken *cr_next_string(CrLexer *l, CrystalDelimiterState d) {
    static const CrystalStringTokenOps ops = {{cr_advance, peek, current, string_line}, string_end, string_newline};
    CrToken *t = &l->token;
    int start = position(l);
    while (!l->error.message.len) {
        bool was_newline = t->type == CRYSTAL_TOK_NEWLINE;
        reset(l);
        t->delimiter_state = d;
        int part = position(l);
        Str value = STR_INIT;
        CrystalStringToken r = crystal_scan_string_token(&d, was_newline, &ops, l, append, &value);
        if (r.escape.unterminated)
            unterminated(l, d);
        else if (r.escape.error)
            fail(l, r.escape.error);
        else if (r.escape.continuation) {
            str_free(&value);
            continue;
        } else {
            t->type = r.kind;
            if (r.nesting_delta) {
                t->delimiter_state = d;
                t->delimiter_state.open_count += r.nesting_delta;
            }
            if (t->type == CRYSTAL_TOK_STRING)
                set_str(l, r.source_text ? cr_since(l, part) : cr_take(l->arena, &value));
            t->invalid_escape = r.escape.invalid_escape;
        }
        str_free(&value);
        break;
    }
    if (l->error.message.len)
        t->type = CRYSTAL_TOK_EOF_;
    raw(l, start);
    return t;
}
typedef struct {
    CrLexer *lexer;
    Str text;
} ArrayCursor;
static uint32_t array_advance(void *data) {
    ArrayCursor *c = data;
    return cr_next_char(c->lexer);
}
static int array_position(void *data) {
    ArrayCursor *c = data;
    return position(c->lexer);
}
static void array_append(void *data, const char *p, size_t n) {
    ArrayCursor *c = data;
    str_append_n(&c->text, p, n);
}
CrToken *cr_next_array(CrLexer *l) {
    crystal_lex_delimited_space(&l->cursor, false, cr_advance, l);
    reset(l);
    CrToken *t = &l->token;
    CrystalDelimiterState *d = &t->delimiter_state;
    if (crystal_delimiter_matches(d, current(l), false)) {
        if (l->wants_raw)
            t->raw = cr_encode(l->arena, current(l));
        cr_next_char(l);
        t->type = CRYSTAL_TOK_STRING_ARRAY_END;
        return t;
    }
    int start = position(l);
    ArrayCursor cursor = {.lexer = l};
    static const CrystalStringArrayOps ops = {array_advance, array_position, array_append};
    if (!crystal_scan_string_array(l->src.ptr, current(l), d->nest, d->end, &d->open_count, &ops, &cursor)) {
        t->type = CRYSTAL_TOK_EOF_;
        str_free(&cursor.text);
        return t;
    }
    t->type = CRYSTAL_TOK_STRING;
    set_str(l, cr_take(l->arena, &cursor.text));
    raw(l, start);
    return t;
}

StrView cr_skip_macro_space(CrLexer *l) {
    int start = position(l);
    crystal_lex_delimited_space(&l->cursor, true, cr_advance, l);
    return l->wants_raw ? cr_since(l, start) : SV_LIT("");
}
typedef struct {
    CrLexer *lexer;
    CrMacro macro;
} MacroScan;
static uint32_t macro_advance(void *data, bool check) {
    MacroScan *s = data;
    CrLexer *l = s->lexer;
    if (!check)
        return cr_next_char(l);
    uint32_t c = cr_advance_raw(l);
    if (c == '\n')
        crystal_lex_line(&l->cursor, 1);
    else
        column(l, 1);
    return c;
}
static uint32_t macro_peek(const void *data) {
    const MacroScan *s = data;
    return cr_peek(s->lexer);
}
static uint32_t macro_current(const void *data) {
    const MacroScan *s = data;
    return current(s->lexer);
}
static int macro_position(const void *data) {
    const MacroScan *s = data;
    return position(s->lexer);
}
static void macro_line(void *data) {
    MacroScan *s = data;
    crystal_lex_line(&s->lexer->cursor, 0);
}
static void macro_comment_line(void *data) {
    MacroScan *s = data;
    string_newline(s->lexer);
}
static bool macro_take(void *data) {
    MacroScan *s = data;
    CrystalDelimiterArray *queue = &s->macro.heredocs;
    if (!queue->len)
        return false;
    s->macro.delimiter_state = *queue->items++;
    queue->len--;
    queue->cap--;
    return true;
}
static bool macro_end(void *data) {
    MacroScan *s = data;
    return end_heredoc(s->lexer, s->macro.delimiter_state);
}
static bool macro_start(void *data) {
    MacroScan *s = data;
    CrLexer *l = s->lexer;
    if (l->delimiter_stack.len)
        return false;
    CrystalLexCursor saved = l->cursor;
    CrystalDelimiterState d;
    if (!heredoc_start(l, true, &d)) {
        l->cursor = saved;
        return false;
    }
    arena_push(l->arena, &s->macro.heredocs, d);
    return true;
}
static void interpolation(void *data, bool save) {
    MacroScan *s = data;
    CrLexer *l = s->lexer;
    CrystalDelimiterArray *stack = &l->delimiter_stack;
    if (save)
        arena_push(l->arena, stack, s->macro.delimiter_state);
    else if (stack->len)
        s->macro.delimiter_state = stack->items[--stack->len];
    else
        fail(l, "missing macro delimiter");
}
static bool macro_yield(void *data) {
    MacroScan *s = data;
    CrLexer *l = s->lexer;
    CrystalLexCursor saved = l->cursor;
    if (sequence(l, "ield", true) && !crystal_ident_part_or_end(cr_peek(l)))
        return true;
    l->cursor = saved;
    return false;
}
static CrystalMacroKeyword macro_keyword(void *data, bool beginning) {
    MacroScan *s = data;
    CrLexer *l = s->lexer;
    CrystalLexCursor saved = l->cursor;
    CrystalMacroKeyword k = crystal_macro_keyword(current(l), beginning, cr_advance, peek, l);
    if (k == CRYSTAL_MACRO_KEYWORD_NONE)
        l->cursor = saved;
    return k;
}
CrToken *cr_next_macro(CrLexer *l, CrMacro macro, bool skip_whitespace) {
    reset(l);
    macro.state.yields = false;
    // Appending must not overwrite a queue still visible in a saved token.
    macro.heredocs.cap = macro.heredocs.len;
    if (skip_whitespace)
        cr_skip_macro_space(l);
    CrToken *t = &l->token;
    t->line_number = l->cursor.line_number;
    t->column_number = l->cursor.column_number;
    MacroScan s = {l, macro};
    static const CrystalMacroBodyScanOps ops = {{macro_advance, macro_peek},
                                                macro_current,
                                                macro_position,
                                                macro_line,
                                                macro_comment_line,
                                                macro_take,
                                                macro_end,
                                                macro_start,
                                                interpolation,
                                                macro_yield,
                                                macro_keyword};
    CrystalMacroToken r =
        crystal_macro_scan_token(&s.macro.state, &s.macro.delimiter_state, &l->macro_curly_count, &ops, &s);
    if (r.unterminated)
        fail(l, "unterminated macro");
    t->type = l->error.message.len ? CRYSTAL_TOK_EOF_ : r.kind;
    if (t->type == CRYSTAL_TOK_EOF_)
        return t;
    if (t->type == CRYSTAL_TOK_MACRO_END) {
        t->macro_state = cr_macro();
        return t;
    }
    if (t->type == CRYSTAL_TOK_MACRO_LITERAL || t->type == CRYSTAL_TOK_MACRO_VAR) {
        set_str(l, r.escaped_percent ? SV_LIT("%") : cr_since(l, r.start));
        if (r.escaped_percent)
            t->raw = SV_LIT("%");
        else if (t->type == CRYSTAL_TOK_MACRO_LITERAL)
            raw(l, r.start);
    }
    t->macro_state = s.macro;
    return t;
}
