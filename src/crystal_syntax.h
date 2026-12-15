#pragma once

// The Crystal lexer: a port of the Crystal compiler's own
// (src/compiler/crystal/syntax/{token,lexer}.cr, Crystal 1.19), so mep's
// Crystal language server and formatter read Crystal exactly as the
// compiler does -- the same tokens, the same locations (line and column,
// columns counted in characters), and the same syntax errors, word for
// word. The parser (crystal_parser.h) is, as in the compiler, a subclass
// of the lexer that drives it token by token.
//
// Crystal is Apache-2.0 licensed (Copyright 2012-2026 Manas Technology
// Solutions); this is a derived work, translated to C++ for mep.
//
// What is not ported: the `#<loc:...>` pragmas are lexed (they are
// comments the compiler gives meaning to) but only ever matter inside
// macro expansions, which an editor never sees; the string pool (strings
// are plain std::string); warnings are collected as text.

#include "crystal_lex_text.h"
#include "crystal_token.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace crystal {

/** @brief A position: 1-based line and column (characters, not bytes); line 0 means unknown. */
struct Location {
    int line = 0;
    int column = 0;
    bool known() const { return line > 0; }
    bool operator==(const Location &o) const { return line == o.line && column == o.column; }
    bool operator!=(const Location &o) const { return !(*this == o); }
};

/** @brief A syntax error, as the compiler reports it. */
struct SyntaxError : std::runtime_error {
    SyntaxError(const std::string &msg, int line_, int column_, int size_ = 0)
        : std::runtime_error(msg), line(line_), column(column_), size(size_) {}
    int line;
    int column;
    int size;  // characters the error spans, 0 if not given
};

enum class Keyword : uint8_t {
    None = CRYSTAL_KW_None,
    ABSTRACT = CRYSTAL_KW_ABSTRACT,
    ALIAS = CRYSTAL_KW_ALIAS,
    ALIGNOF = CRYSTAL_KW_ALIGNOF,
    ANNOTATION = CRYSTAL_KW_ANNOTATION,
    AS = CRYSTAL_KW_AS,
    AS_QUESTION = CRYSTAL_KW_AS_QUESTION,
    ASM = CRYSTAL_KW_ASM,
    BEGIN = CRYSTAL_KW_BEGIN,
    BREAK = CRYSTAL_KW_BREAK,
    CASE = CRYSTAL_KW_CASE,
    CLASS = CRYSTAL_KW_CLASS,
    DEF = CRYSTAL_KW_DEF,
    DO = CRYSTAL_KW_DO,
    ELSE = CRYSTAL_KW_ELSE,
    ELSIF = CRYSTAL_KW_ELSIF,
    END = CRYSTAL_KW_END,
    ENSURE = CRYSTAL_KW_ENSURE,
    ENUM = CRYSTAL_KW_ENUM,
    EXTEND = CRYSTAL_KW_EXTEND,
    FALSE = CRYSTAL_KW_FALSE,
    FOR = CRYSTAL_KW_FOR,
    FUN = CRYSTAL_KW_FUN,
    IF = CRYSTAL_KW_IF,
    IN = CRYSTAL_KW_IN,
    INCLUDE = CRYSTAL_KW_INCLUDE,
    INSTANCE_ALIGNOF = CRYSTAL_KW_INSTANCE_ALIGNOF,
    INSTANCE_SIZEOF = CRYSTAL_KW_INSTANCE_SIZEOF,
    IS_A_QUESTION = CRYSTAL_KW_IS_A_QUESTION,
    LIB = CRYSTAL_KW_LIB,
    MACRO = CRYSTAL_KW_MACRO,
    MODULE = CRYSTAL_KW_MODULE,
    NEXT = CRYSTAL_KW_NEXT,
    NIL = CRYSTAL_KW_NIL,
    NIL_QUESTION = CRYSTAL_KW_NIL_QUESTION,
    OF = CRYSTAL_KW_OF,
    OFFSETOF = CRYSTAL_KW_OFFSETOF,
    OUT = CRYSTAL_KW_OUT,
    POINTEROF = CRYSTAL_KW_POINTEROF,
    PRIVATE = CRYSTAL_KW_PRIVATE,
    PROTECTED = CRYSTAL_KW_PROTECTED,
    REQUIRE = CRYSTAL_KW_REQUIRE,
    RESCUE = CRYSTAL_KW_RESCUE,
    RESPONDS_TO_QUESTION = CRYSTAL_KW_RESPONDS_TO_QUESTION,
    RETURN = CRYSTAL_KW_RETURN,
    SELECT = CRYSTAL_KW_SELECT,
    SELF = CRYSTAL_KW_SELF,
    SIZEOF = CRYSTAL_KW_SIZEOF,
    STRUCT = CRYSTAL_KW_STRUCT,
    SUPER = CRYSTAL_KW_SUPER,
    THEN = CRYSTAL_KW_THEN,
    TRUE = CRYSTAL_KW_TRUE,
    TYPE = CRYSTAL_KW_TYPE,
    TYPEOF = CRYSTAL_KW_TYPEOF,
    UNINITIALIZED = CRYSTAL_KW_UNINITIALIZED,
    UNION = CRYSTAL_KW_UNION,
    UNLESS = CRYSTAL_KW_UNLESS,
    UNTIL = CRYSTAL_KW_UNTIL,
    VERBATIM = CRYSTAL_KW_VERBATIM,
    WHEN = CRYSTAL_KW_WHEN,
    WHILE = CRYSTAL_KW_WHILE,
    WITH = CRYSTAL_KW_WITH,
    YIELD = CRYSTAL_KW_YIELD,
};

/** @brief The keyword's spelling ("as?", "is_a?", "def"...). */
const char *KeywordName(Keyword k);

enum class Tok : uint8_t {
    EOF_ = CRYSTAL_TOK_EOF_,
    SPACE = CRYSTAL_TOK_SPACE,
    NEWLINE = CRYSTAL_TOK_NEWLINE,
    IDENT = CRYSTAL_TOK_IDENT,
    CONST = CRYSTAL_TOK_CONST,
    INSTANCE_VAR = CRYSTAL_TOK_INSTANCE_VAR,
    CLASS_VAR = CRYSTAL_TOK_CLASS_VAR,
    CHAR = CRYSTAL_TOK_CHAR,
    STRING = CRYSTAL_TOK_STRING,
    SYMBOL = CRYSTAL_TOK_SYMBOL,
    NUMBER = CRYSTAL_TOK_NUMBER,
    UNDERSCORE = CRYSTAL_TOK_UNDERSCORE,
    COMMENT = CRYSTAL_TOK_COMMENT,
    DELIMITER_START = CRYSTAL_TOK_DELIMITER_START,
    DELIMITER_END = CRYSTAL_TOK_DELIMITER_END,
    STRING_ARRAY_START = CRYSTAL_TOK_STRING_ARRAY_START,
    INTERPOLATION_START = CRYSTAL_TOK_INTERPOLATION_START,
    SYMBOL_ARRAY_START = CRYSTAL_TOK_SYMBOL_ARRAY_START,
    STRING_ARRAY_END = CRYSTAL_TOK_STRING_ARRAY_END,
    GLOBAL = CRYSTAL_TOK_GLOBAL,
    GLOBAL_MATCH_DATA_INDEX = CRYSTAL_TOK_GLOBAL_MATCH_DATA_INDEX,
    MAGIC_DIR = CRYSTAL_TOK_MAGIC_DIR,
    MAGIC_END_LINE = CRYSTAL_TOK_MAGIC_END_LINE,
    MAGIC_FILE = CRYSTAL_TOK_MAGIC_FILE,
    MAGIC_LINE = CRYSTAL_TOK_MAGIC_LINE,
    MACRO_LITERAL = CRYSTAL_TOK_MACRO_LITERAL,
    MACRO_EXPRESSION_START = CRYSTAL_TOK_MACRO_EXPRESSION_START,
    MACRO_CONTROL_START = CRYSTAL_TOK_MACRO_CONTROL_START,
    MACRO_VAR = CRYSTAL_TOK_MACRO_VAR,
    MACRO_END = CRYSTAL_TOK_MACRO_END,
    OP_BANG = CRYSTAL_TOK_OP_BANG,
    OP_BANG_EQ = CRYSTAL_TOK_OP_BANG_EQ,
    OP_BANG_TILDE = CRYSTAL_TOK_OP_BANG_TILDE,
    OP_DOLLAR_QUESTION = CRYSTAL_TOK_OP_DOLLAR_QUESTION,
    OP_DOLLAR_TILDE = CRYSTAL_TOK_OP_DOLLAR_TILDE,
    OP_PERCENT = CRYSTAL_TOK_OP_PERCENT,
    OP_PERCENT_EQ = CRYSTAL_TOK_OP_PERCENT_EQ,
    OP_PERCENT_RCURLY = CRYSTAL_TOK_OP_PERCENT_RCURLY,
    OP_AMP = CRYSTAL_TOK_OP_AMP,
    OP_AMP_AMP = CRYSTAL_TOK_OP_AMP_AMP,
    OP_AMP_AMP_EQ = CRYSTAL_TOK_OP_AMP_AMP_EQ,
    OP_AMP_STAR = CRYSTAL_TOK_OP_AMP_STAR,
    OP_AMP_STAR_STAR = CRYSTAL_TOK_OP_AMP_STAR_STAR,
    OP_AMP_STAR_EQ = CRYSTAL_TOK_OP_AMP_STAR_EQ,
    OP_AMP_PLUS = CRYSTAL_TOK_OP_AMP_PLUS,
    OP_AMP_PLUS_EQ = CRYSTAL_TOK_OP_AMP_PLUS_EQ,
    OP_AMP_MINUS = CRYSTAL_TOK_OP_AMP_MINUS,
    OP_AMP_MINUS_EQ = CRYSTAL_TOK_OP_AMP_MINUS_EQ,
    OP_AMP_EQ = CRYSTAL_TOK_OP_AMP_EQ,
    OP_LPAREN = CRYSTAL_TOK_OP_LPAREN,
    OP_RPAREN = CRYSTAL_TOK_OP_RPAREN,
    OP_STAR = CRYSTAL_TOK_OP_STAR,
    OP_STAR_STAR = CRYSTAL_TOK_OP_STAR_STAR,
    OP_STAR_STAR_EQ = CRYSTAL_TOK_OP_STAR_STAR_EQ,
    OP_STAR_EQ = CRYSTAL_TOK_OP_STAR_EQ,
    OP_PLUS = CRYSTAL_TOK_OP_PLUS,
    OP_PLUS_EQ = CRYSTAL_TOK_OP_PLUS_EQ,
    OP_COMMA = CRYSTAL_TOK_OP_COMMA,
    OP_MINUS = CRYSTAL_TOK_OP_MINUS,
    OP_MINUS_EQ = CRYSTAL_TOK_OP_MINUS_EQ,
    OP_MINUS_GT = CRYSTAL_TOK_OP_MINUS_GT,
    OP_PERIOD = CRYSTAL_TOK_OP_PERIOD,
    OP_PERIOD_PERIOD = CRYSTAL_TOK_OP_PERIOD_PERIOD,
    OP_PERIOD_PERIOD_PERIOD = CRYSTAL_TOK_OP_PERIOD_PERIOD_PERIOD,
    OP_SLASH = CRYSTAL_TOK_OP_SLASH,
    OP_SLASH_SLASH = CRYSTAL_TOK_OP_SLASH_SLASH,
    OP_SLASH_SLASH_EQ = CRYSTAL_TOK_OP_SLASH_SLASH_EQ,
    OP_SLASH_EQ = CRYSTAL_TOK_OP_SLASH_EQ,
    OP_COLON = CRYSTAL_TOK_OP_COLON,
    OP_COLON_COLON = CRYSTAL_TOK_OP_COLON_COLON,
    OP_SEMICOLON = CRYSTAL_TOK_OP_SEMICOLON,
    OP_LT = CRYSTAL_TOK_OP_LT,
    OP_LT_LT = CRYSTAL_TOK_OP_LT_LT,
    OP_LT_LT_EQ = CRYSTAL_TOK_OP_LT_LT_EQ,
    OP_LT_EQ = CRYSTAL_TOK_OP_LT_EQ,
    OP_LT_EQ_GT = CRYSTAL_TOK_OP_LT_EQ_GT,
    OP_EQ = CRYSTAL_TOK_OP_EQ,
    OP_EQ_EQ = CRYSTAL_TOK_OP_EQ_EQ,
    OP_EQ_EQ_EQ = CRYSTAL_TOK_OP_EQ_EQ_EQ,
    OP_EQ_GT = CRYSTAL_TOK_OP_EQ_GT,
    OP_EQ_TILDE = CRYSTAL_TOK_OP_EQ_TILDE,
    OP_GT = CRYSTAL_TOK_OP_GT,
    OP_GT_EQ = CRYSTAL_TOK_OP_GT_EQ,
    OP_GT_GT = CRYSTAL_TOK_OP_GT_GT,
    OP_GT_GT_EQ = CRYSTAL_TOK_OP_GT_GT_EQ,
    OP_QUESTION = CRYSTAL_TOK_OP_QUESTION,
    OP_AT_LSQUARE = CRYSTAL_TOK_OP_AT_LSQUARE,
    OP_LSQUARE = CRYSTAL_TOK_OP_LSQUARE,
    OP_LSQUARE_RSQUARE = CRYSTAL_TOK_OP_LSQUARE_RSQUARE,
    OP_LSQUARE_RSQUARE_EQ = CRYSTAL_TOK_OP_LSQUARE_RSQUARE_EQ,
    OP_LSQUARE_RSQUARE_QUESTION = CRYSTAL_TOK_OP_LSQUARE_RSQUARE_QUESTION,
    OP_RSQUARE = CRYSTAL_TOK_OP_RSQUARE,
    OP_CARET = CRYSTAL_TOK_OP_CARET,
    OP_CARET_EQ = CRYSTAL_TOK_OP_CARET_EQ,
    OP_GRAVE = CRYSTAL_TOK_OP_GRAVE,
    OP_LCURLY = CRYSTAL_TOK_OP_LCURLY,
    OP_LCURLY_PERCENT = CRYSTAL_TOK_OP_LCURLY_PERCENT,
    OP_LCURLY_LCURLY = CRYSTAL_TOK_OP_LCURLY_LCURLY,
    OP_BAR = CRYSTAL_TOK_OP_BAR,
    OP_BAR_EQ = CRYSTAL_TOK_OP_BAR_EQ,
    OP_BAR_BAR = CRYSTAL_TOK_OP_BAR_BAR,
    OP_BAR_BAR_EQ = CRYSTAL_TOK_OP_BAR_BAR_EQ,
    OP_RCURLY = CRYSTAL_TOK_OP_RCURLY,
    OP_TILDE = CRYSTAL_TOK_OP_TILDE,
};

/** @brief Token::Kind#to_s: "EOF", "IDENT", "+=", "__FILE__"... */
const char *TokName(Tok t);
bool IsOperator(Tok t);
bool IsAssignmentOperator(Tok t);
bool IsUnaryOperator(Tok t);
bool IsMagic(Tok t);

enum class NumberKind : uint8_t {
    I8 = CRYSTAL_NUM_I8,
    I16 = CRYSTAL_NUM_I16,
    I32 = CRYSTAL_NUM_I32,
    I64 = CRYSTAL_NUM_I64,
    I128 = CRYSTAL_NUM_I128,
    U8 = CRYSTAL_NUM_U8,
    U16 = CRYSTAL_NUM_U16,
    U32 = CRYSTAL_NUM_U32,
    U64 = CRYSTAL_NUM_U64,
    U128 = CRYSTAL_NUM_U128,
    F32 = CRYSTAL_NUM_F32,
    F64 = CRYSTAL_NUM_F64,
};
const char *NumberKindName(NumberKind k);  // "i32", "f64"...
inline bool IsFloat(NumberKind k) { return k == NumberKind::F32 || k == NumberKind::F64; }

enum class DelimiterKind : uint8_t {
    STRING = CRYSTAL_DELIMITER_STRING,
    REGEX = CRYSTAL_DELIMITER_REGEX,
    STRING_ARRAY = CRYSTAL_DELIMITER_STRING_ARRAY,
    SYMBOL_ARRAY = CRYSTAL_DELIMITER_SYMBOL_ARRAY,
    COMMAND = CRYSTAL_DELIMITER_COMMAND,
    HEREDOC = CRYSTAL_DELIMITER_HEREDOC,
};

/**
 * @brief Token::DelimiterState. `nest`/`end` are characters, except for a heredoc,
 *        whose identifier is `heredoc` and whose nest/end characters are never matched.
 */
struct DelimiterState : CrystalDelimiterState {
    DelimiterState() : CrystalDelimiterState{} {
        crystal_delimiter_init(this, CRYSTAL_DELIMITER_STRING, 0, 0, true);
    }
    DelimiterState(const DelimiterState& other) : CrystalDelimiterState{} { crystal_delimiter_copy(this, &other); }
    DelimiterState(DelimiterState&& other) noexcept : CrystalDelimiterState{} { crystal_delimiter_move(this, &other); }
    DelimiterState& operator=(const DelimiterState& other) {
        crystal_delimiter_copy(this, &other);
        return *this;
    }
    DelimiterState& operator=(DelimiterState&& other) noexcept {
        crystal_delimiter_move(this, &other);
        return *this;
    }
    ~DelimiterState() { crystal_delimiter_free(this); }
    DelimiterKind kind() const { return static_cast<DelimiterKind>(delimiter_kind); }

    static DelimiterState Make(DelimiterKind k, char32_t n, char32_t e, bool escapes = true) {
        DelimiterState d;
        crystal_delimiter_init(&d, static_cast<CrystalDelimiterKind>(k), n, e, escapes);
        return d;
    }
    static DelimiterState MakeCount(DelimiterKind k, char32_t n, char32_t e, int count) {
        DelimiterState d = Make(k, n, e);
        d.open_count = count;
        return d;
    }
    static DelimiterState Heredoc(const std::string &id, bool escapes) {
        DelimiterState d;
        crystal_delimiter_init(&d, CRYSTAL_DELIMITER_HEREDOC, 0, 0, escapes);
        str_set(&d.heredoc, sv_make(id.data(), id.size()));
        return d;
    }
    bool is_heredoc() const { return delimiter_kind == CRYSTAL_DELIMITER_HEREDOC; }
    /** @brief `when string_end` against a character: never true for a heredoc. */
    bool end_is(char32_t c) const { return crystal_delimiter_matches(this, c, false); }
    bool nest_is(char32_t c) const { return crystal_delimiter_matches(this, c, true); }
    DelimiterState with_open_count_delta(int d) const {
        DelimiterState s = *this;
        s.open_count += d;
        return s;
    }
    DelimiterState with_heredoc_indent(int i) const {
        DelimiterState s = *this;
        s.heredoc_indent = i;
        return s;
    }
    /** @brief The end delimiter as text (heredoc identifier or the character). */
    std::string end_text() const;
};

class DelimiterList {
public:
    DelimiterList() = default;
    DelimiterList(const DelimiterList& other) { crystal_delimiter_array_copy(&array_, &other.array_); }
    DelimiterList(DelimiterList&& other) noexcept : array_(other.array_) { other.array_ = {}; }
    DelimiterList& operator=(const DelimiterList& other) {
        crystal_delimiter_array_copy(&array_, &other.array_);
        return *this;
    }
    DelimiterList& operator=(DelimiterList&& other) noexcept {
        if (this != &other) {
            crystal_delimiter_array_free(&array_);
            array_ = other.array_;
            other.array_ = {};
        }
        return *this;
    }
    ~DelimiterList() { crystal_delimiter_array_free(&array_); }
    bool empty() const { return array_.len == 0; }
    void push_back(const DelimiterState& state) { crystal_delimiter_array_push(&array_, &state); }
    bool take(bool front, DelimiterState& state) { return crystal_delimiter_array_take(&array_, front, &state); }

private:
    CrystalDelimiterArray array_{};
};

/** @brief Token::MacroState. */
struct MacroState : CrystalMacroLexState {
    DelimiterState delimiter_state;
    DelimiterList heredocs;

    MacroState() { crystal_macro_lex_state_init(this); }
};

/** @brief What a token's `value` holds. */
enum class TokValue : uint8_t { None, Char, String, Keyword };

struct TokenText : CrystalTokenText {
    TokenText() : CrystalTokenText{} {}
    TokenText(const TokenText& other) : CrystalTokenText{} { crystal_token_text_copy(this, &other); }
    TokenText(TokenText&& other) noexcept : CrystalTokenText(other) { static_cast<CrystalTokenText&>(other) = {}; }
    TokenText& operator=(const TokenText& other) {
        crystal_token_text_copy(this, &other);
        return *this;
    }
    TokenText& operator=(TokenText&& other) noexcept {
        if (this != &other) {
            crystal_token_text_free(this);
            static_cast<CrystalTokenText&>(*this) = other;
            static_cast<CrystalTokenText&>(other) = {};
        }
        return *this;
    }
    ~TokenText() { crystal_token_text_free(this); }
};

struct Token : TokenText, CrystalTokenMetadata {
    Token() : CrystalTokenMetadata{} {}
    Tok type = Tok::EOF_;
    TokValue vkind = TokValue::None;
    Keyword kw = Keyword::None;  // value when vkind == Keyword
    NumberKind number_kind = NumberKind::I32;
    DelimiterState delimiter_state;
    MacroState macro_state;

    Location location() const { return has_location ? Location{override_line, override_column} : Location{line_number, column_number}; }
    bool keyword() const { return type == Tok::IDENT && vkind == TokValue::Keyword; }
    bool keyword(Keyword k) const { return type == Tok::IDENT && vkind == TokValue::Keyword && kw == k; }
    /** @brief Token#to_s: the value if any, else the kind's name. */
    std::string to_s() const;
    /** @brief `@token.value.to_s` (empty when there is no value). */
    std::string value_s() const;
    std::string_view string_value() const { return {str_cstr(&str), str.len}; }
    std::string_view raw_view() const { return {str_cstr(&raw), raw.len}; }
    std::string doc_string() const { return {str_cstr(&doc), doc.len}; }
    void set_raw(std::string_view value) { str_set(&raw, sv_make(value.data(), value.size())); }
    void set_str(std::string_view value) {
        vkind = TokValue::String;
        str_set(&str, sv_make(value.data(), value.size()));
    }
    void set_char(char32_t c) {
        vkind = TokValue::Char;
        ch = c;
    }
    void set_kw(Keyword k) {
        vkind = TokValue::Keyword;
        kw = k;
    }
    void copy_from(const Token &o);
};

/** @brief UTF-8 helpers shared by the lexer, parser and formatter. */
std::string Utf8Encode(char32_t c);
size_t Utf8Length(std::string_view s);  // characters
/** @brief Char#inspect: 'a', '\n', '\u{1F600}'... */
std::string CharInspect(char32_t c);
/** @brief String#inspect: "a\n\"b\"". */
std::string StringInspect(std::string_view s);

class Lexer : protected CrystalLexCursor {
public:
    explicit Lexer(std::string_view src);
    virtual ~Lexer() = default;

    virtual Token &next_token();
    Token &next_string_token(const DelimiterState &delimiter_state);
    Token &next_string_array_token();
    Token &next_macro_token(const MacroState &macro_state, bool skip_whitespace);

    Token &token() { return token_; }
    const Token &token() const { return token_; }

    // Options (Crystal's `property?`s).
    bool doc_enabled = false;
    bool comments_enabled = false;
    bool count_whitespace = false;
    bool wants_raw = false;
    bool slash_is_regex = true;
    bool wants_def_or_macro_name_ = false;
    bool wants_symbol = true;

    using CrystalLexCursor::line_number;
    using CrystalLexCursor::column_number;

    std::vector<std::string> warnings;  // "line:col: message"

    /** @brief When set, the text of every comment next_token skips or returns is appended (the formatter's check). */
    std::vector<std::string> *comment_sink = nullptr;

    class HeredocQueue {
    public:
        HeredocQueue() = default;
        HeredocQueue(const HeredocQueue& other) { crystal_heredoc_queue_copy(&queue_, &other.queue_); }
        HeredocQueue& operator=(const HeredocQueue& other) {
            crystal_heredoc_queue_copy(&queue_, &other.queue_);
            return *this;
        }
        ~HeredocQueue() { crystal_heredoc_queue_free(&queue_); }
        bool empty() const { return queue_.len == 0; }
        void push(const DelimiterState& state, void* item) { crystal_heredoc_queue_push(&queue_, &state, item); }
        void reverse() { crystal_heredoc_queue_reverse(&queue_); }
        bool take(DelimiterState& state, void*& item) { return crystal_heredoc_queue_take(&queue_, &state, &item); }

    private:
        CrystalHeredocQueue queue_{};
    } heredocs;

    Location token_end_location();
    void slash_is_regex_on() { slash_is_regex = true; }
    void slash_is_not_regex() { slash_is_regex = false; }

    void next_token_skip_space();
    void next_token_skip_space_or_newline();
    void next_token_skip_statement_end();
    Token &next_token_never_a_symbol();
    void skip_space();
    void skip_space_or_newline();
    void skip_statement_end();
    /** @brief Skips whitespace in macro code; returns it when wants_raw (as the original does). */
    std::string skip_macro_whitespace();

    char32_t current_char() const { return cur_; }
    char32_t peek_next_char() const;
    int current_pos() const { return pos_; }
    void set_current_pos(int pos);
    std::string_view string() const { return src_; }
    std::string string_range(int start) const { return string_range(start, pos_); }
    std::string string_range(int start, int end) const {
        return std::string(src_.substr(static_cast<size_t>(start), static_cast<size_t>(end - start)));
    }

    static bool ident_start(char32_t c) { return crystal_ident_start(c); }
    static bool ident_part(char32_t c) { return crystal_ident_part(c); }
    static bool is_ident(std::string_view name);
    static bool is_setter(std::string_view name);
    static bool ident_part_or_end(char32_t c) { return crystal_ident_part_or_end(c); }
    static char32_t closing_char(char32_t c);
    char32_t closing_char() const { return closing_char(cur_); }

    static uint32_t advance_cursor(void* context);
    char32_t next_char();
    char32_t next_char_no_column_increment();
    char32_t next_char_check_line();
    /** @brief Char::Reader#previous_char: steps back one character (the column is the caller's). */
    void previous_char();
    void next_char_tok(Tok t) {
        next_char();
        token_.type = t;
    }

    /** @brief Runs `f`; when it returns false the reader goes back where it was. */
    template <typename F>
    bool lookahead(F &&f, bool preserve_token_on_fail = false) {
        int old_pos = pos_, old_line = line_number, old_column = column_number;
        if (preserve_token_on_fail) temp_token_.copy_from(token_);
        bool result = f();
        if (!result) {
            decode_at(old_pos);
            line_number = old_line;
            column_number = old_column;
            if (preserve_token_on_fail) token_.copy_from(temp_token_);
        }
        return result;
    }

    [[noreturn]] void raise(const std::string &message) { raise(message, line_number, column_number); }
    [[noreturn]] void raise(const std::string &message, int line, int column, int size = 0) {
        throw SyntaxError(message, line, column, size);
    }
    [[noreturn]] void raise(const std::string &message, const Location &loc) {
        throw SyntaxError(message, loc.line, loc.column);
    }
    [[noreturn]] void raise_at_token(const std::string &message, const Token &tok, int size = 0) {
        throw SyntaxError(message, tok.line_number, tok.column_number, size);
    }
    [[noreturn]] void unknown_token();

protected:
    void wants_def_or_macro_name_begin() { wants_def_or_macro_name_ = true; }
    void wants_def_or_macro_name_end() { wants_def_or_macro_name_ = false; }

    std::string_view src_;
    Token token_;
    Token temp_token_;
    bool wants_regex_ = true;
    bool comment_is_doc_ = true;
    bool has_token_end_location_ = false;
    Location token_end_location_;
    DelimiterList delimiter_state_stack_;
    int macro_curly_count_ = 0;

    void skip_tokens(CrystalLexSkipMode mode);
    void decode_at(int pos);
    void reset_token();
    void incr_column_number(int d = 1);
    void incr_line_number(int column);  // column < 0: keep the column
    void incr_line_number() { incr_line_number(1); }
    bool char_sequence(std::initializer_list<char32_t> chars, bool column_increment = true);
    bool handle_slash_r_slash_n_or_slash_n();
    void set_token_raw_from_start(int start);

    Token &consume_comment(int start);
    void consume_doc();
    void skip_comment();
    const CrystalSpaceOps& space_ops();
    void consume_whitespace();
    void consume_newlines();
    void symbol(const std::string &value);
    void next_char_and_symbol(const std::string &value) {
        next_char();
        symbol(value);
    }
    void scan_number(int start, bool negative = false);
    void raise_value_doesnt_fit_in(const char *type, int start, int pos_before_suffix,
                                   const char *alternative = nullptr);
    bool check_heredoc_end(const DelimiterState &ds);
    [[noreturn]] void raise_unterminated_quoted(const DelimiterState &ds);
    enum class MacroKeywordState {
        None = CRYSTAL_MACRO_KEYWORD_NONE,
        AbstractDef = CRYSTAL_MACRO_KEYWORD_ABSTRACT_DEF,
        Other = CRYSTAL_MACRO_KEYWORD_BLOCK,
    };
    MacroKeywordState macro_starts_with_keyword(bool beginning_of_line);
    const char* read_heredoc_start(bool probe, CrystalHeredocStart* result);
    bool check_heredoc_start(DelimiterState *out);
    void delimited_pair(DelimiterKind kind, char32_t nest, char32_t end, int start, bool allow_escapes = true,
                        bool advance = true);
    void consume_loc_pragma();
    void consume_heredoc_start(int start);
    void consume_symbol();
};

}  // namespace crystal
