// The Crystal lexer: a port of src/compiler/crystal/syntax/lexer.cr
// (Crystal 1.19). See crystal_syntax.h. Function for function, in the
// order of the original, except that the original's character trie for
// keywords is a table lookup here with its exceptions written out
// (Lexer::next_token's identifier branch says which).

#include "crystal_syntax.h"
#include "crystal_lex_text.h"
#include "crystal_lex_number.h"

#include <cstdio>

namespace crystal {

// --- names --------------------------------------------------------------------------

const char *KeywordName(Keyword k) { return crystal_keyword_name(static_cast<CrystalKeyword>(k)); }
const char *TokName(Tok t) { return crystal_token_name(static_cast<CrystalTokenKind>(t)); }
bool IsOperator(Tok t) { return crystal_token_is_operator(static_cast<CrystalTokenKind>(t)); }
bool IsAssignmentOperator(Tok t) { return crystal_token_is_assignment(static_cast<CrystalTokenKind>(t)); }
bool IsUnaryOperator(Tok t) { return crystal_token_is_unary(static_cast<CrystalTokenKind>(t)); }
bool IsMagic(Tok t) { return crystal_token_is_magic(static_cast<CrystalTokenKind>(t)); }
const char *NumberKindName(NumberKind k) { return crystal_number_kind_name(static_cast<CrystalNumberKind>(k)); }

// --- UTF-8 and inspect ------------------------------------------------------------

std::string Utf8Encode(char32_t c) {
    char out[4];
    size_t length = crystal_utf8_encode(c, out);
    return {out, length};
}

size_t Utf8Length(std::string_view text) { return crystal_utf8_length(text.data(), text.size()); }

namespace {
void AppendInspection(void* data, const char* text, size_t length) {
    static_cast<std::string*>(data)->append(text, length);
}
}  // namespace

std::string CharInspect(char32_t c) {
    std::string out;
    crystal_char_inspect(c, AppendInspection, &out);
    return out;
}

std::string StringInspect(std::string_view text) {
    std::string out;
    crystal_string_inspect(text.data(), text.size(), AppendInspection, &out);
    return out;
}

std::string DelimiterState::end_text() const { return is_heredoc() ? std::string(str_cstr(&heredoc), heredoc.len) : Utf8Encode(end); }

std::string Token::value_s() const {
    switch (vkind) {
        case TokValue::None: return "";
        case TokValue::Char: return Utf8Encode(ch);
        case TokValue::String: return std::string(string_value());
        case TokValue::Keyword: return KeywordName(kw);
    }
    return "";
}

std::string Token::to_s() const { return vkind != TokValue::None ? value_s() : std::string(TokName(type)); }

void Token::copy_from(const Token &o) {
    type = o.type;
    vkind = o.vkind;
    crystal_token_copy_value(this, this, &o, &o);
    kw = o.kw;
    number_kind = o.number_kind;
    delimiter_state = o.delimiter_state;
    macro_state = o.macro_state;
}

// --- the reader ---------------------------------------------------------------------

Lexer::Lexer(std::string_view src) : src_(src) {
    crystal_lex_cursor_init(this);
    decode_at(0);
}

void Lexer::decode_at(int pos) {
    if (!crystal_lex_decode(this, src_.data(), src_.size(), pos)) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "Unexpected byte 0x%x at position %d, malformed UTF-8",
                      static_cast<unsigned>(static_cast<unsigned char>(src_[static_cast<size_t>(pos)])), pos);
        // InvalidByteSequenceError is not a SyntaxException; the compiler
        // reports it without a location.
        throw SyntaxError(buf, 0, 0);
    }
}

char32_t Lexer::peek_next_char() const {
    return crystal_lex_peek(this, src_.data(), src_.size());
}

void Lexer::set_current_pos(int pos) { decode_at(pos); }

char32_t Lexer::next_char_no_column_increment() {
    if (cur_width_ > 0) decode_at(pos_ + cur_width_);
    return cur_;
}

void Lexer::previous_char() {
    if (pos_ != 0) decode_at(crystal_lex_previous(this, src_.data()));
}

uint32_t Lexer::advance_cursor(void* context) { return static_cast<Lexer*>(context)->next_char(); }

char32_t Lexer::next_char() {
    incr_column_number();
    return next_char_no_column_increment();
}

char32_t Lexer::next_char_check_line() {
    const char32_t c = next_char_no_column_increment();
    if (c == '\n') {
        incr_line_number();
    } else {
        incr_column_number();
    }
    return c;
}

void Lexer::incr_column_number(int d) { crystal_lex_column(this, d); }

void Lexer::incr_line_number(int column) { crystal_lex_line(this, column); }

bool Lexer::char_sequence(std::initializer_list<char32_t> chars, bool column_increment) {
    for (char32_t c : chars) {
        const char32_t got = column_increment ? next_char() : next_char_no_column_increment();
        if (got != c) return false;
    }
    return true;
}

bool Lexer::handle_slash_r_slash_n_or_slash_n() {
    const bool is_slash_r = cur_ == '\r';
    if (is_slash_r) {
        if (next_char() != '\n') raise("expecting '\\n' after '\\r'");
    }
    return is_slash_r;
}

void Lexer::set_token_raw_from_start(int start) {
    if (wants_raw) token_.set_raw(string_range(start));
}

void Lexer::unknown_token() {
    std::string ch = CharInspect(cur_);
    raise("unknown token: " + ch, line_number, column_number);
}

char32_t Lexer::closing_char(char32_t c) {
    return crystal_closing_delimiter(c);
}

bool Lexer::is_ident(std::string_view name) {
    return crystal_name_is_ident(name.data(), name.size());
}

bool Lexer::is_setter(std::string_view name) {
    return crystal_name_is_setter(name.data(), name.size());
}

void Lexer::reset_token() {
    token_.vkind = TokValue::None;
    crystal_token_reset(&token_, &token_, static_cast<CrystalTokenKind>(token_.type), line_number, column_number);
    has_token_end_location_ = false;
}

Location Lexer::token_end_location() {
    if (!has_token_end_location_) {
        token_end_location_ = Location{line_number, column_number - 1};
        has_token_end_location_ = true;
    }
    return token_end_location_;
}

void Lexer::next_token_skip_space() {
    next_token();
    skip_space();
}

void Lexer::next_token_skip_space_or_newline() {
    next_token();
    skip_space_or_newline();
}

void Lexer::next_token_skip_statement_end() {
    next_token();
    skip_statement_end();
}

Token &Lexer::next_token_never_a_symbol() {
    wants_symbol = false;
    next_token();
    wants_symbol = true;
    return token_;
}

void Lexer::skip_tokens(CrystalLexSkipMode mode) {
    crystal_lex_skip_tokens(mode, static_cast<CrystalTokenKind>(token_.type), [](void* data) {
        return static_cast<CrystalTokenKind>(static_cast<Lexer*>(data)->next_token().type);
    }, this);
}

void Lexer::skip_space() { skip_tokens(CRYSTAL_LEX_SKIP_SPACE); }

void Lexer::skip_space_or_newline() { skip_tokens(CRYSTAL_LEX_SKIP_LINES); }

void Lexer::skip_statement_end() { skip_tokens(CRYSTAL_LEX_SKIP_STATEMENT); }

// --- next_token ---------------------------------------------------------------------

Token &Lexer::next_token() {
    comment_is_doc_ = crystal_comment_doc_position(static_cast<CrystalTokenKind>(token_.type), comment_is_doc_);
    reset_token();

    const CrystalLexCommentOps comment_ops{
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->cur_; },
        [](void* context) { return static_cast<Lexer*>(context)->pos_; },
        [](void* context) {
            auto& lexer = *static_cast<Lexer*>(context);
            if (!lexer.lookahead([&] { return lexer.char_sequence({'<', 'l', 'o', 'c', ':'}, false); })) return false;
            lexer.next_char_no_column_increment();
            lexer.consume_loc_pragma();
            return true;
        },
        [](void* context, int start) {
            auto& lexer = *static_cast<Lexer*>(context);
            if (lexer.comment_sink) {
                const auto suffix = lexer.src_.substr(static_cast<size_t>(start));
                lexer.comment_sink->emplace_back(suffix.substr(0, crystal_comment_line_length(suffix.data(), suffix.size())));
            }
        },
        [](void* context) { static_cast<Lexer*>(context)->consume_doc(); },
        [](void* context) { static_cast<Lexer*>(context)->skip_comment(); },
        [](void* context, int start) { static_cast<Lexer*>(context)->consume_comment(start); },
    };
    if (crystal_scan_comments(doc_enabled, comment_is_doc_, comments_enabled, &comment_ops, this)) return token_;

    int start = pos_;
    bool reset_regex_flags = true;

    const auto dispatch = crystal_lex_dispatch(cur_);
    switch (dispatch) {
        case CRYSTAL_LEX_EOF:
            token_.type = Tok::EOF_;
            break;
        case CRYSTAL_LEX_SPACE:
        case CRYSTAL_LEX_CONTINUATION:
        case CRYSTAL_LEX_NEWLINE:
        case CRYSTAL_LEX_CR: {
            const bool continued = cur_ == '\\';
            const auto action = crystal_lex_line_token(this, advance_cursor, this);
            if (action == CRYSTAL_LEX_LINE_INVALID_ESCAPE) unknown_token();
            if (action == CRYSTAL_LEX_LINE_INVALID_CR) {
                if (continued) raise("expecting '\\n' after '\\r'");
                raise("expected '\\n' after '\\r'");
            }
            reset_regex_flags = false;
            if (action == CRYSTAL_LEX_LINE_BREAK) {
                token_.type = Tok::NEWLINE;
                consume_newlines();
            } else {
                if (action == CRYSTAL_LEX_LINE_CONTINUED) token_.passed_backslash_newline = true;
                consume_whitespace();
            }
            break;
        }
        case CRYSTAL_LEX_FIXED:
        case CRYSTAL_LEX_SIGN:
        case CRYSTAL_LEX_SLASH:
        case CRYSTAL_LEX_COLON: {
            const int line = line_number, column = column_number;
            if (dispatch == CRYSTAL_LEX_SIGN) token_.start = start;
            const auto op = crystal_scan_operator(dispatch, cur_, wants_def_or_macro_name_, slash_is_regex,
                wants_regex_, wants_symbol, advance_cursor,
                [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->peek_next_char(); }, this);
            switch (op.action) {
                case CRYSTAL_OPERATOR_DIRECT: token_.type = static_cast<Tok>(op.kind); break;
                case CRYSTAL_OPERATOR_OPEN_HEREDOC: consume_heredoc_start(start); break;
                case CRYSTAL_OPERATOR_OPEN_REGEX:
                    delimited_pair(DelimiterKind::REGEX, '/', '/', start, true, false);
                    break;
                case CRYSTAL_OPERATOR_OPEN_SYMBOL: consume_symbol(); break;
                case CRYSTAL_OPERATOR_SCAN_SIGNED: scan_number(start, op.negative); break;
                case CRYSTAL_OPERATOR_ERROR:
                    if (op.at_start) raise(op.error, line, column);
                    raise(op.error);
            }
            break;
        }
        case CRYSTAL_LEX_PERCENT:
        case CRYSTAL_LEX_BACKTICK:
        case CRYSTAL_LEX_STRING: {
            const auto quote = crystal_scan_quote(cur_, wants_def_or_macro_name_, advance_cursor,
                [](void* data) -> uint32_t { return static_cast<Lexer*>(data)->peek_next_char(); }, this);
            token_.type = static_cast<Tok>(quote.kind);
            if (token_.type == Tok::DELIMITER_START) {
                delimited_pair(static_cast<DelimiterKind>(quote.delimiter), quote.open, quote.close, start,
                               quote.escapes, false);
            } else if (token_.type == Tok::SYMBOL_ARRAY_START || token_.type == Tok::STRING_ARRAY_START) {
                if (wants_raw) token_.set_raw("%" + Utf8Encode(quote.prefix) + Utf8Encode(quote.open));
                token_.delimiter_state = DelimiterState::Make(static_cast<DelimiterKind>(quote.delimiter),
                                                             quote.open, quote.close);
            }
            break;
        }
        case CRYSTAL_LEX_SEMICOLON:
            reset_regex_flags = false;
            next_char_tok(Tok::OP_SEMICOLON);
            break;
        case CRYSTAL_LEX_CHAR: {
            const int line = line_number, column = column_number;
            token_.type = Tok::CHAR;
            const auto literal = crystal_char_literal(advance_cursor, [](void* data) -> uint32_t {
                return static_cast<Lexer*>(data)->peek_next_char();
            }, this);
            if (literal.invalid_escape)
                raise("invalid char escape sequence '\\" + Utf8Encode(literal.invalid_escape) + "'", line, column);
            if (literal.error) {
                if (literal.at_open) raise(literal.error, line, column);
                raise(literal.error);
            }
            token_.set_char(literal.value);
            set_token_raw_from_start(start);
            break;
        }
        case CRYSTAL_LEX_AT:
        case CRYSTAL_LEX_DOLLAR: {
            const auto sigil = crystal_scan_sigil(cur_, start, advance_cursor, [](void* data) {
                return static_cast<Lexer*>(data)->pos_;
            }, this);
            if (sigil.invalid) unknown_token();
            token_.type = static_cast<Tok>(sigil.kind);
            if (sigil.has_value) token_.set_str(string_range(sigil.value_start));
            break;
        }
        case CRYSTAL_LEX_NUMBER:
            scan_number(start);
            break;
        case CRYSTAL_LEX_KEYWORD_OR_IDENT:
        case CRYSTAL_LEX_CONST:
        case CRYSTAL_LEX_IDENT: {
            const auto ident = crystal_scan_identifier(dispatch, sv_make(src_.data(), src_.size()), this,
                advance_cursor, [](void* data) -> uint32_t { return static_cast<Lexer*>(data)->peek_next_char(); },
                this);
            token_.type = static_cast<Tok>(ident.kind);
            if (ident.keyword != CRYSTAL_KW_None) token_.set_kw(static_cast<Keyword>(ident.keyword));
            if (ident.has_text) token_.set_str(src_.substr(static_cast<size_t>(start), static_cast<size_t>(pos_ - start)));
            if (ident.keep_regex_flags) return token_;
            break;
        }
        case CRYSTAL_LEX_UNKNOWN:
            unknown_token();
    }

    if (reset_regex_flags) {
        wants_regex_ = true;
        slash_is_regex = false;
    }
    return token_;
}

Token &Lexer::consume_comment(int start) {
    skip_comment();
    token_.type = Tok::COMMENT;
    token_.set_str(string_range(start));
    return token_;
}

void Lexer::consume_doc() {
    if (cur_ == ' ') next_char();
    const int start = pos_;
    skip_comment();
    if (token_.has_doc) {
        str_push(&token_.doc, '\n');
    } else {
        token_.has_doc = true;
        str_clear(&token_.doc);
    }
    const auto text = string_range(start);
    str_append_n(&token_.doc, text.data(), text.size());
}

void Lexer::skip_comment() {
    crystal_scan_to_char(cur_, '\n', [](void* context) -> uint32_t {
        return static_cast<Lexer*>(context)->next_char_no_column_increment();
    }, this);
}

const CrystalSpaceOps& Lexer::space_ops() {
    static constexpr CrystalSpaceOps ops{
        [](void* context, bool columns) -> uint32_t {
            auto& lexer = *static_cast<Lexer*>(context);
            return columns ? lexer.next_char() : lexer.next_char_no_column_increment();
        },
        [](void* context, bool continuation) {
            auto& lexer = *static_cast<Lexer*>(context);
            if (continuation) {
                lexer.incr_line_number();
                lexer.token_.passed_backslash_newline = true;
            } else {
                lexer.incr_line_number(-1);
                lexer.token_.has_doc = false;
                str_clear(&lexer.token_.doc);
            }
        },
    };
    return ops;
}

void Lexer::consume_whitespace() {
    const int start = pos_;
    next_char_tok(Tok::SPACE);
    CrystalSpaceResult result = crystal_scan_space(cur_, &space_ops(), this);
    if (result == CRYSTAL_SPACE_UNKNOWN) unknown_token();
    if (result == CRYSTAL_SPACE_CONTINUATION_CR) raise("expecting '\\n' after '\\r'");
    if (count_whitespace) token_.set_str(string_range(start));
}

void Lexer::consume_newlines() {
    if (!heredocs.empty() || count_whitespace) return;
    if (crystal_scan_newlines(cur_, &space_ops(), this) == CRYSTAL_SPACE_BARE_CR)
        raise("expected '\\n' after '\\r'");
}

void Lexer::symbol(const std::string &value) {
    token_.type = Tok::SYMBOL;
    token_.set_str(value);
    if (wants_raw) token_.set_raw(":" + value);
}

// --- numbers ------------------------------------------------------------------------

void Lexer::raise_value_doesnt_fit_in(const char *type, int start, int pos_before_suffix, const char *alternative) {
    std::string msg = string_range(start, pos_before_suffix) + " doesn't fit in an " + type;
    if (alternative) msg += std::string(", try using the suffix ") + alternative;
    raise_at_token(msg, token_, pos_ - start);
}

void Lexer::scan_number(int start, bool negative) {
    token_.type = Tok::NUMBER;
    const CrystalNumberCursor cursor{
        advance_cursor,
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->peek_next_char(); },
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->cur_; },
        [](void* context) { return static_cast<Lexer*>(context)->pos_; },
    };
    CrystalNumberBody body{};
    if (const char* error = crystal_scan_number_body(start, &cursor, this, &body)) {
        if (body.suffix_error) raise(error);
        raise_at_token(error, token_, pos_ - start);
    }
    set_token_raw_from_start(start);

    const int pos_before_suffix = pos_ - body.suffix_size;
    const auto raw = src_.substr(static_cast<size_t>(body.after_prefix),
                                 static_cast<size_t>(pos_before_suffix - body.after_prefix));
    int digits;
    const bool has_value = crystal_number_normalize(&body, sv_make(raw.data(), raw.size()),
        src_[static_cast<size_t>(start)], &token_.str, &digits);
    if (has_value) token_.vkind = TokValue::String;
    const auto value = token_.string_value();
    const auto type = crystal_number_type(&body, digits, value.data(), value.size(), negative, has_value);
    token_.number_kind = static_cast<NumberKind>(type.kind);
    if (type.invalid_decimal_suffix) {
        raise_at_token(std::string("Invalid suffix ") + NumberKindName(token_.number_kind) + " for decimal number",
                       token_, pos_ - start);
    }
    if (type.negative_unsigned) {
        raise_at_token("Invalid negative value " + string_range(start, pos_before_suffix) + " for " + type.bounds_type,
                       token_, pos_ - start);
    }
    if (type.bounds_type) raise_value_doesnt_fit_in(type.bounds_type, start, pos_before_suffix, type.alternative);
    if (type.unsigned_warning) {
        warnings.push_back(std::to_string(token_.line_number) + ":" + std::to_string(token_.column_number) +
                           ": " + string_range(start, pos_before_suffix) +
                           " doesn't fit in an Int64, try using the suffix u64 or i128");
    }
}

// --- strings ------------------------------------------------------------------------

Token &Lexer::next_string_token(const DelimiterState &delimiter_state_in) {
    const DelimiterState delimiter_state = delimiter_state_in;  // may alias token_.delimiter_state
    const bool was_newline = token_.type == Tok::NEWLINE;
    reset_token();

    token_.line_number = line_number;
    token_.delimiter_state = delimiter_state;

    const int start = pos_;
    struct Context {
        Lexer& lexer;
        const DelimiterState& delimiter;
    } context{*this, delimiter_state};
    const CrystalStringTokenOps ops{
        {
            [](void* data) -> uint32_t { return static_cast<Context*>(data)->lexer.next_char(); },
            [](void* data) -> uint32_t { return static_cast<Context*>(data)->lexer.peek_next_char(); },
            [](void* data) -> uint32_t { return static_cast<Context*>(data)->lexer.cur_; },
            [](void* data) {
                auto& lexer = static_cast<Context*>(data)->lexer;
                lexer.incr_line_number();
                lexer.token_.line_number = lexer.line_number;
            },
        },
        [](void* data) {
            auto& ctx = *static_cast<Context*>(data);
            return ctx.lexer.check_heredoc_end(ctx.delimiter);
        },
        [](void* data) {
            auto& lexer = static_cast<Context*>(data)->lexer;
            lexer.incr_line_number(1);
            lexer.token_.line_number = lexer.line_number;
            lexer.token_.column_number = lexer.column_number;
        },
    };
    std::string value;
    const auto result = crystal_scan_string_token(&delimiter_state, was_newline, &ops, &context,
        [](void* output, const char* text, size_t size) { static_cast<std::string*>(output)->append(text, size); },
        &value);
    if (result.escape.unterminated) raise_unterminated_quoted(delimiter_state);
    if (result.escape.error) raise(result.escape.error);
    if (result.escape.continuation) {
        next_string_token(delimiter_state);
    } else {
        token_.type = static_cast<Tok>(result.kind);
        if (result.nesting_delta) token_.delimiter_state = delimiter_state.with_open_count_delta(result.nesting_delta);
        if (token_.type == Tok::STRING)
            token_.set_str(result.source_text ? string_range(start) : std::move(value));
        token_.invalid_escape = result.escape.invalid_escape;
    }
    set_token_raw_from_start(start);
    return token_;
}

bool Lexer::check_heredoc_end(const DelimiterState &ds) {
    const std::string string_end = ds.end_text();
    const int old_pos = pos_;
    const int old_column = column_number;

    static constexpr CrystalHeredocOps ops{
        advance_cursor,
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->peek_next_char(); },
        [](void* context) { return static_cast<Lexer*>(context)->column_number; },
    };
    int indent;
    if (crystal_heredoc_end(string_end.data(), string_end.size(), cur_, &ops, this, &indent)) {
        token_.type = Tok::DELIMITER_END;
        token_.delimiter_state = ds.with_heredoc_indent(indent);
        return true;
    }

    set_current_pos(old_pos);
    column_number = old_column;
    token_.column_number = column_number;
    return false;
}

void Lexer::raise_unterminated_quoted(const DelimiterState &ds) {
    std::string msg;
    switch (ds.kind()) {
        case DelimiterKind::COMMAND: msg = "Unterminated command literal"; break;
        case DelimiterKind::REGEX: msg = "Unterminated regular expression"; break;
        case DelimiterKind::HEREDOC:
            msg = "Unterminated heredoc: can't find \"" + ds.end_text() + "\" anywhere before the end of file";
            break;
        case DelimiterKind::STRING: msg = "Unterminated string literal"; break;
        default: msg = "unreachable";
    }
    raise(msg, line_number, column_number);
}

// --- macros -------------------------------------------------------------------------

Token &Lexer::next_macro_token(const MacroState &macro_state_in, bool skip_whitespace) {
    const MacroState macro_state = macro_state_in;  // may alias token_.macro_state
    reset_token();

    CrystalMacroLexState scanning = macro_state;
    scanning.yields = false;
    DelimiterState delimiter_state = macro_state.delimiter_state;
    DelimiterList heredocs_ = macro_state.heredocs;

    auto make_state = [&]() {
        MacroState s;
        static_cast<CrystalMacroLexState&>(s) = scanning;
        s.delimiter_state = delimiter_state;
        s.heredocs = heredocs_;
        return s;
    };

    if (skip_whitespace) skip_macro_whitespace();

    token_.has_location = false;
    token_.line_number = line_number;
    token_.column_number = column_number;

    struct ScanContext {
        Lexer& lexer;
        DelimiterState& delimiter;
        DelimiterList& heredocs;
    } context{*this, delimiter_state, heredocs_};
    const CrystalMacroBodyScanOps scan_ops{
        {
            [](void* data, bool check_line) -> uint32_t {
                auto& lexer = static_cast<ScanContext*>(data)->lexer;
                return check_line ? lexer.next_char_check_line() : lexer.next_char();
            },
            [](const void* data) -> uint32_t { return static_cast<const ScanContext*>(data)->lexer.peek_next_char(); },
        },
        [](const void* data) -> uint32_t { return static_cast<const ScanContext*>(data)->lexer.cur_; },
        [](const void* data) { return static_cast<const ScanContext*>(data)->lexer.pos_; },
        [](void* data) { static_cast<ScanContext*>(data)->lexer.incr_line_number(0); },
        [](void* data) {
            auto& lexer = static_cast<ScanContext*>(data)->lexer;
            lexer.incr_line_number();
            lexer.token_.line_number = lexer.line_number;
            lexer.token_.column_number = lexer.column_number;
        },
        [](void* data) {
            auto& ctx = *static_cast<ScanContext*>(data);
            return ctx.heredocs.take(true, ctx.delimiter);
        },
        [](void* data) {
            auto& ctx = *static_cast<ScanContext*>(data);
            return ctx.lexer.check_heredoc_end(ctx.delimiter);
        },
        [](void* data) {
            auto& ctx = *static_cast<ScanContext*>(data);
            auto& lexer = ctx.lexer;
            DelimiterState heredoc;
            if (!lexer.delimiter_state_stack_.empty() ||
                !lexer.lookahead([&] { return lexer.check_heredoc_start(&heredoc); })) return false;
            ctx.heredocs.push_back(heredoc);
            return true;
        },
        [](void* data, bool save) {
            auto& ctx = *static_cast<ScanContext*>(data);
            auto& stack = ctx.lexer.delimiter_state_stack_;
            if (save) stack.push_back(ctx.delimiter);
            else if (!stack.take(false, ctx.delimiter)) ctx.lexer.raise("missing macro delimiter");
        },
        [](void* data) {
            auto& lexer = static_cast<ScanContext*>(data)->lexer;
            return lexer.lookahead([&] {
                return lexer.char_sequence({'i', 'e', 'l', 'd'}) && !ident_part_or_end(lexer.peek_next_char());
            });
        },
        [](void* data, bool beginning) -> CrystalMacroKeyword {
            auto& lexer = static_cast<ScanContext*>(data)->lexer;
            MacroKeywordState keyword = MacroKeywordState::None;
            lexer.lookahead([&] {
                keyword = lexer.macro_starts_with_keyword(beginning);
                return keyword != MacroKeywordState::None;
            });
            switch (keyword) {
                case MacroKeywordState::None: return CRYSTAL_MACRO_KEYWORD_NONE;
                case MacroKeywordState::AbstractDef: return CRYSTAL_MACRO_KEYWORD_ABSTRACT_DEF;
                default: return CRYSTAL_MACRO_KEYWORD_BLOCK;
            }
        },
    };
    const auto token = crystal_macro_scan_token(&scanning, &delimiter_state, &macro_curly_count_, &scan_ops, &context);
    if (token.unterminated) raise("unterminated macro");
    token_.type = static_cast<Tok>(token.kind);
    if (token_.type == Tok::EOF_) return token_;
    if (token_.type == Tok::MACRO_END) {
        token_.macro_state = MacroState();
        return token_;
    }
    if (token_.type == Tok::MACRO_LITERAL || token_.type == Tok::MACRO_VAR) {
        token_.set_str(token.escaped_percent ? "%" : string_range(token.start));
        if (token.escaped_percent) token_.set_raw("%");
        else if (token_.type == Tok::MACRO_LITERAL) set_token_raw_from_start(token.start);
    }
    token_.macro_state = make_state();
    return token_;
}

std::string Lexer::skip_macro_whitespace() {
    const int start = pos_;
    crystal_lex_delimited_space(this, true, advance_cursor, this);
    return wants_raw ? string_range(start) : std::string();
}

Lexer::MacroKeywordState Lexer::macro_starts_with_keyword(bool beginning_of_line) {
    return static_cast<MacroKeywordState>(crystal_macro_keyword(cur_, beginning_of_line, advance_cursor,
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->peek_next_char(); }, this));
}

const char* Lexer::read_heredoc_start(bool probe, CrystalHeredocStart* result) {
    const CrystalMacroCursorOps cursor{
        [](void* context, bool) -> uint32_t { return static_cast<Lexer*>(context)->next_char(); },
        [](const void* context) -> uint32_t { return static_cast<const Lexer*>(context)->peek_next_char(); },
    };
    return crystal_heredoc_start(probe, cur_, &cursor, [](const void* context) {
        return static_cast<const Lexer*>(context)->pos_;
    }, this, result);
}

bool Lexer::check_heredoc_start(DelimiterState *out) {
    CrystalHeredocStart result{};
    if (read_heredoc_start(true, &result)) return false;
    *out = DelimiterState::Heredoc(string_range(result.start, result.end), result.escapes);
    return true;
}

void Lexer::delimited_pair(DelimiterKind kind, char32_t nest, char32_t end, int start, bool allow_escapes,
                           bool advance) {
    if (advance) next_char();
    token_.type = Tok::DELIMITER_START;
    token_.delimiter_state = DelimiterState::Make(kind, nest, end, allow_escapes);
    set_token_raw_from_start(start);
}

Token &Lexer::next_string_array_token() {
    crystal_lex_delimited_space(this, false, advance_cursor, this);

    reset_token();

    if (token_.delimiter_state.end_is(cur_)) {
        if (wants_raw) token_.set_raw(Utf8Encode(cur_));
        next_char_tok(Tok::STRING_ARRAY_END);
        return token_;
    }

    const int start = pos_;
    struct ArrayCursor {
        Lexer& lexer;
        std::string value;
    };
    ArrayCursor cursor{*this, {}};
    static constexpr CrystalStringArrayOps ops{
        [](void* context) -> uint32_t { return static_cast<ArrayCursor*>(context)->lexer.next_char(); },
        [](void* context) { return static_cast<ArrayCursor*>(context)->lexer.pos_; },
        [](void* context, const char* text, size_t length) {
            static_cast<ArrayCursor*>(context)->value.append(text, length);
        },
    };
    auto& delimiter = token_.delimiter_state;
    if (!crystal_scan_string_array(src_.data(), cur_, delimiter.nest, delimiter.end,
                                   &delimiter.open_count, &ops, &cursor)) {
        token_.type = Tok::EOF_;
        return token_;
    }
    token_.type = Tok::STRING;
    token_.set_str(std::move(cursor.value));
    set_token_raw_from_start(start);
    return token_;
}

void Lexer::consume_loc_pragma() {
    const CrystalLocOps ops{
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->cur_; },
        [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->next_char_no_column_increment(); },
        advance_cursor,
        [](void* context) { return static_cast<Lexer*>(context)->pos_; },
        [](void* context, int count) { static_cast<Lexer*>(context)->incr_column_number(count); },
    };
    const auto pragma = crystal_scan_loc_pragma(cur_, &ops, this);
    if (pragma.error) raise(pragma.error);
    if (crystal_lex_apply_location(this, pragma)) {
        token_.line_number = line_number;
        token_.column_number = column_number;
    }
}

void Lexer::consume_heredoc_start(int start) {
    CrystalHeredocStart result{};
    if (const char* error = read_heredoc_start(false, &result)) raise(error);
    token_.type = Tok::DELIMITER_START;
    token_.delimiter_state = DelimiterState::Heredoc(string_range(result.start, result.end), result.escapes);
    set_token_raw_from_start(start);
}

void Lexer::consume_symbol() {
    const char32_t c = cur_;
    bool invalid;
    if (const char* spelling = crystal_operator_symbol(c, advance_cursor, this, &invalid)) {
        symbol(spelling);
        return;
    }
    if (invalid) unknown_token();
    switch (c) {
        case ':': next_char_tok(Tok::OP_COLON_COLON); return;
        case '"': {
            const int line = line_number, column = column_number;
            const int start = pos_ + 1;
            std::string io;
            const CrystalLiteralEscapeOps ops{
                advance_cursor,
                [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->peek_next_char(); },
                [](void* context) -> uint32_t { return static_cast<Lexer*>(context)->cur_; },
                [](void* context) { static_cast<Lexer*>(context)->incr_line_number(-1); },
            };
            bool unterminated;
            if (const char* error = crystal_quoted_symbol(&ops, this, [](void* output, const char* text, size_t size) {
                    static_cast<std::string*>(output)->append(text, size);
                }, &io, &unterminated)) {
                if (unterminated) raise(error, line, column);
                raise(error);
            }
            token_.type = Tok::SYMBOL;
            token_.set_str(io);
            next_char();
            set_token_raw_from_start(start - 2);
            return;
        }
        default:
            if (ident_start(c)) {
                const int start = pos_;
                crystal_ident_run(next_char(), advance_cursor, this);
                if (crystal_ident_suffix(cur_, peek_next_char(), true)) next_char();
                token_.type = Tok::SYMBOL;
                token_.set_str(string_range(start));
                set_token_raw_from_start(start - 1);
            } else {
                token_.type = Tok::OP_COLON;
            }
    }
}

}  // namespace crystal
