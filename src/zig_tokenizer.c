/**
 * @file zig_tokenizer.c
 * @brief Zig's tokenizer (lib/std/zig/tokenizer.zig, Zig 0.16), ported
 *        state for state.
 *
 * Ported from Zig, MIT license, Copyright (c) Zig contributors; the notice is
 * in zig_ast_core.h. Each `continue :state X` of the Zig source is a `goto X` here;
 * states that advance on entry (`self.index += 1` first) do so at their label,
 * exactly as in the Zig switch, so the two read side by side.
 */
#include "zig_tokenizer.h"


static const StrView kTokenTagNames[] = {
#define ZIG_X(name) {#name, sizeof(#name) - 1},
    ZIG_TOKEN_TAGS(ZIG_X)
#undef ZIG_X
};

typedef struct Keyword {
    const char *text;
    ZigTokenTag tag;
} Keyword;

static const Keyword kKeywords[] = {
    {"addrspace", ZIG_TOKEN_keyword_addrspace},
    {"align", ZIG_TOKEN_keyword_align},
    {"allowzero", ZIG_TOKEN_keyword_allowzero},
    {"and", ZIG_TOKEN_keyword_and},
    {"anyframe", ZIG_TOKEN_keyword_anyframe},
    {"anytype", ZIG_TOKEN_keyword_anytype},
    {"asm", ZIG_TOKEN_keyword_asm},
    {"break", ZIG_TOKEN_keyword_break},
    {"callconv", ZIG_TOKEN_keyword_callconv},
    {"catch", ZIG_TOKEN_keyword_catch},
    {"comptime", ZIG_TOKEN_keyword_comptime},
    {"const", ZIG_TOKEN_keyword_const},
    {"continue", ZIG_TOKEN_keyword_continue},
    {"defer", ZIG_TOKEN_keyword_defer},
    {"else", ZIG_TOKEN_keyword_else},
    {"enum", ZIG_TOKEN_keyword_enum},
    {"errdefer", ZIG_TOKEN_keyword_errdefer},
    {"error", ZIG_TOKEN_keyword_error},
    {"export", ZIG_TOKEN_keyword_export},
    {"extern", ZIG_TOKEN_keyword_extern},
    {"fn", ZIG_TOKEN_keyword_fn},
    {"for", ZIG_TOKEN_keyword_for},
    {"if", ZIG_TOKEN_keyword_if},
    {"inline", ZIG_TOKEN_keyword_inline},
    {"noalias", ZIG_TOKEN_keyword_noalias},
    {"noinline", ZIG_TOKEN_keyword_noinline},
    {"nosuspend", ZIG_TOKEN_keyword_nosuspend},
    {"opaque", ZIG_TOKEN_keyword_opaque},
    {"or", ZIG_TOKEN_keyword_or},
    {"orelse", ZIG_TOKEN_keyword_orelse},
    {"packed", ZIG_TOKEN_keyword_packed},
    {"pub", ZIG_TOKEN_keyword_pub},
    {"resume", ZIG_TOKEN_keyword_resume},
    {"return", ZIG_TOKEN_keyword_return},
    {"linksection", ZIG_TOKEN_keyword_linksection},
    {"struct", ZIG_TOKEN_keyword_struct},
    {"suspend", ZIG_TOKEN_keyword_suspend},
    {"switch", ZIG_TOKEN_keyword_switch},
    {"test", ZIG_TOKEN_keyword_test},
    {"threadlocal", ZIG_TOKEN_keyword_threadlocal},
    {"try", ZIG_TOKEN_keyword_try},
    {"union", ZIG_TOKEN_keyword_union},
    {"unreachable", ZIG_TOKEN_keyword_unreachable},
    {"var", ZIG_TOKEN_keyword_var},
    {"volatile", ZIG_TOKEN_keyword_volatile},
    {"while", ZIG_TOKEN_keyword_while},
};

static bool isIdentChar(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= '0' && c <= '9');
}

static bool isIdentStart(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }

// '_', 'a'...'d', 'f'...'o', 'q'...'z', 'A'...'D', 'F'...'O', 'Q'...'Z', '0'...'9'
static bool isNumberBodyChar(unsigned char c) {
    if (c == '_' || (c >= '0' && c <= '9')) return true;
    if (c == 'e' || c == 'E' || c == 'p' || c == 'P') return false;
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// 0x01...0x09, 0x0b...0x1f, 0x7f
static bool isControlNoLf(unsigned char c) { return (c >= 0x01 && c <= 0x09) || (c >= 0x0b && c <= 0x1f) || c == 0x7f; }

// 0x01...0x09, 0x0b...0x0c, 0x0e...0x1f, 0x7f
static bool isControlNoLfCr(unsigned char c) {
    return (c >= 0x01 && c <= 0x09) || c == 0x0b || c == 0x0c || (c >= 0x0e && c <= 0x1f) || c == 0x7f;
}


StrView zig_token_tag_name(ZigTokenTag tag) {
    return tag < ZIG_TOKEN_TAG_COUNT ? kTokenTagNames[tag] : SV_LIT("");
}

bool zig_token_keyword(StrView bytes, ZigTokenTag *tag) {
    for (size_t i = 0; i < sizeof(kKeywords) / sizeof(kKeywords[0]); i++) {
        if (!sv_eq_cstr(bytes, kKeywords[i].text)) continue;
        if (tag) *tag = kKeywords[i].tag;
        return true;
    }
    return false;
}

StrView zig_token_lexeme(ZigTokenTag tag) {
    switch (tag) {
        case ZIG_TOKEN_invalid:
        case ZIG_TOKEN_identifier:
        case ZIG_TOKEN_string_literal:
        case ZIG_TOKEN_multiline_string_literal_line:
        case ZIG_TOKEN_char_literal:
        case ZIG_TOKEN_eof:
        case ZIG_TOKEN_builtin:
        case ZIG_TOKEN_number_literal:
        case ZIG_TOKEN_doc_comment:
        case ZIG_TOKEN_container_doc_comment: return SV_LIT("");
        case ZIG_TOKEN_invalid_periodasterisks: return SV_LIT(".**");
        case ZIG_TOKEN_bang: return SV_LIT("!");
        case ZIG_TOKEN_pipe: return SV_LIT("|");
        case ZIG_TOKEN_pipe_pipe: return SV_LIT("||");
        case ZIG_TOKEN_pipe_equal: return SV_LIT("|=");
        case ZIG_TOKEN_equal: return SV_LIT("=");
        case ZIG_TOKEN_equal_equal: return SV_LIT("==");
        case ZIG_TOKEN_equal_angle_bracket_right: return SV_LIT("=>");
        case ZIG_TOKEN_bang_equal: return SV_LIT("!=");
        case ZIG_TOKEN_l_paren: return SV_LIT("(");
        case ZIG_TOKEN_r_paren: return SV_LIT(")");
        case ZIG_TOKEN_semicolon: return SV_LIT(";");
        case ZIG_TOKEN_percent: return SV_LIT("%");
        case ZIG_TOKEN_percent_equal: return SV_LIT("%=");
        case ZIG_TOKEN_l_brace: return SV_LIT("{");
        case ZIG_TOKEN_r_brace: return SV_LIT("}");
        case ZIG_TOKEN_l_bracket: return SV_LIT("[");
        case ZIG_TOKEN_r_bracket: return SV_LIT("]");
        case ZIG_TOKEN_period: return SV_LIT(".");
        case ZIG_TOKEN_period_asterisk: return SV_LIT(".*");
        case ZIG_TOKEN_ellipsis2: return SV_LIT("..");
        case ZIG_TOKEN_ellipsis3: return SV_LIT("...");
        case ZIG_TOKEN_caret: return SV_LIT("^");
        case ZIG_TOKEN_caret_equal: return SV_LIT("^=");
        case ZIG_TOKEN_plus: return SV_LIT("+");
        case ZIG_TOKEN_plus_plus: return SV_LIT("++");
        case ZIG_TOKEN_plus_equal: return SV_LIT("+=");
        case ZIG_TOKEN_plus_percent: return SV_LIT("+%");
        case ZIG_TOKEN_plus_percent_equal: return SV_LIT("+%=");
        case ZIG_TOKEN_plus_pipe: return SV_LIT("+|");
        case ZIG_TOKEN_plus_pipe_equal: return SV_LIT("+|=");
        case ZIG_TOKEN_minus: return SV_LIT("-");
        case ZIG_TOKEN_minus_equal: return SV_LIT("-=");
        case ZIG_TOKEN_minus_percent: return SV_LIT("-%");
        case ZIG_TOKEN_minus_percent_equal: return SV_LIT("-%=");
        case ZIG_TOKEN_minus_pipe: return SV_LIT("-|");
        case ZIG_TOKEN_minus_pipe_equal: return SV_LIT("-|=");
        case ZIG_TOKEN_asterisk: return SV_LIT("*");
        case ZIG_TOKEN_asterisk_equal: return SV_LIT("*=");
        case ZIG_TOKEN_asterisk_asterisk: return SV_LIT("**");
        case ZIG_TOKEN_asterisk_percent: return SV_LIT("*%");
        case ZIG_TOKEN_asterisk_percent_equal: return SV_LIT("*%=");
        case ZIG_TOKEN_asterisk_pipe: return SV_LIT("*|");
        case ZIG_TOKEN_asterisk_pipe_equal: return SV_LIT("*|=");
        case ZIG_TOKEN_arrow: return SV_LIT("->");
        case ZIG_TOKEN_colon: return SV_LIT(":");
        case ZIG_TOKEN_slash: return SV_LIT("/");
        case ZIG_TOKEN_slash_equal: return SV_LIT("/=");
        case ZIG_TOKEN_comma: return SV_LIT(",");
        case ZIG_TOKEN_ampersand: return SV_LIT("&");
        case ZIG_TOKEN_ampersand_equal: return SV_LIT("&=");
        case ZIG_TOKEN_question_mark: return SV_LIT("?");
        case ZIG_TOKEN_angle_bracket_left: return SV_LIT("<");
        case ZIG_TOKEN_angle_bracket_left_equal: return SV_LIT("<=");
        case ZIG_TOKEN_angle_bracket_angle_bracket_left: return SV_LIT("<<");
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_equal: return SV_LIT("<<=");
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe: return SV_LIT("<<|");
        case ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe_equal: return SV_LIT("<<|=");
        case ZIG_TOKEN_angle_bracket_right: return SV_LIT(">");
        case ZIG_TOKEN_angle_bracket_right_equal: return SV_LIT(">=");
        case ZIG_TOKEN_angle_bracket_angle_bracket_right: return SV_LIT(">>");
        case ZIG_TOKEN_angle_bracket_angle_bracket_right_equal: return SV_LIT(">>=");
        case ZIG_TOKEN_tilde: return SV_LIT("~");
        default: break;
    }
    // keyword_*: the name after the prefix.
    StrView name = zig_token_tag_name(tag);
    if (sv_starts_with(name, SV_LIT("keyword_"))) return sv_tail(name, 8);
    return SV_LIT("");
}

StrView zig_token_symbol(ZigTokenTag tag) {
    StrView lex = zig_token_lexeme(tag);
    if (lex.len) return lex;
    switch (tag) {
        case ZIG_TOKEN_invalid: return SV_LIT("invalid token");
        case ZIG_TOKEN_identifier: return SV_LIT("an identifier");
        case ZIG_TOKEN_string_literal: return SV_LIT("a string literal");
        case ZIG_TOKEN_multiline_string_literal_line: return SV_LIT("a multiline string literal");
        case ZIG_TOKEN_char_literal: return SV_LIT("a character literal");
        case ZIG_TOKEN_eof: return SV_LIT("EOF");
        case ZIG_TOKEN_builtin: return SV_LIT("a builtin function");
        case ZIG_TOKEN_number_literal: return SV_LIT("a number literal");
        case ZIG_TOKEN_doc_comment:
        case ZIG_TOKEN_container_doc_comment: return SV_LIT("a document comment");
        default: return SV_LIT("");
    }
}

ZigTokenizer zig_tokenizer_init(const char *buffer, size_t len) {
    // Skip the UTF-8 BOM if present.
    bool bom = len >= 3 && (unsigned char)buffer[0] == 0xEF &&
               (unsigned char)buffer[1] == 0xBB && (unsigned char)buffer[2] == 0xBF;
    return (ZigTokenizer){buffer, len, bom ? 3u : 0u};
}

static inline unsigned char at(const char *buffer, size_t index) {
    return (unsigned char)buffer[index];
}

ZigToken zig_tokenizer_next(ZigTokenizer *tokenizer) {
    const char *buffer = tokenizer->buffer;
    size_t len = tokenizer->len, index = tokenizer->index;
    ZigToken result = {ZIG_TOKEN_invalid, index, 0};

    // state: start
start:
    switch (at(buffer, index)) {
        case 0:
            if (index == len) goto eof;
            goto invalid;
        case ' ':
        case '\n':
        case '\t':
        case '\r':
            index += 1;
            result.start = index;
            goto start;
        case '"': result.tag = ZIG_TOKEN_string_literal; goto string_literal;
        case '\'': result.tag = ZIG_TOKEN_char_literal; goto char_literal;
        case '@': goto saw_at_sign;
        case '=': goto equal;
        case '!': goto bang;
        case '|': goto pipe;
        case '(': result.tag = ZIG_TOKEN_l_paren; index += 1; goto done;
        case ')': result.tag = ZIG_TOKEN_r_paren; index += 1; goto done;
        case '[': result.tag = ZIG_TOKEN_l_bracket; index += 1; goto done;
        case ']': result.tag = ZIG_TOKEN_r_bracket; index += 1; goto done;
        case ';': result.tag = ZIG_TOKEN_semicolon; index += 1; goto done;
        case ',': result.tag = ZIG_TOKEN_comma; index += 1; goto done;
        case '?': result.tag = ZIG_TOKEN_question_mark; index += 1; goto done;
        case ':': result.tag = ZIG_TOKEN_colon; index += 1; goto done;
        case '%': goto percent;
        case '*': goto asterisk;
        case '+': goto plus;
        case '<': goto angle_bracket_left;
        case '>': goto angle_bracket_right;
        case '^': goto caret;
        case '\\': result.tag = ZIG_TOKEN_multiline_string_literal_line; goto backslash;
        case '{': result.tag = ZIG_TOKEN_l_brace; index += 1; goto done;
        case '}': result.tag = ZIG_TOKEN_r_brace; index += 1; goto done;
        case '~': result.tag = ZIG_TOKEN_tilde; index += 1; goto done;
        case '.': goto period;
        case '-': goto minus;
        case '/': goto slash;
        case '&': goto ampersand;
        default:
            if (isIdentStart(at(buffer, index))) {
                result.tag = ZIG_TOKEN_identifier;
                goto identifier;
            }
            if (at(buffer, index) >= '0' && at(buffer, index) <= '9') {
                result.tag = ZIG_TOKEN_number_literal;
                index += 1;
                goto int_;
            }
            goto invalid;
    }

expect_newline:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index == len) {
                result.tag = ZIG_TOKEN_invalid;
                goto done;
            }
            goto invalid;
        case '\n':
            index += 1;
            result.start = index;
            goto start;
        default: goto invalid;
    }

invalid:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index == len) {
                result.tag = ZIG_TOKEN_invalid;
                goto done;
            }
            goto invalid;
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        default: goto invalid;
    }

saw_at_sign:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        case '"': result.tag = ZIG_TOKEN_identifier; goto string_literal;
        default:
            if (isIdentStart(at(buffer, index))) {
                result.tag = ZIG_TOKEN_builtin;
                goto builtin;
            }
            goto invalid;
    }

ampersand:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_ampersand_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_ampersand;
    }
    goto done;

asterisk:
    index += 1;
    switch (at(buffer, index)) {
        case '=': result.tag = ZIG_TOKEN_asterisk_equal; index += 1; goto done;
        case '*': result.tag = ZIG_TOKEN_asterisk_asterisk; index += 1; goto done;
        case '%': goto asterisk_percent;
        case '|': goto asterisk_pipe;
        default: result.tag = ZIG_TOKEN_asterisk; goto done;
    }

asterisk_percent:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_asterisk_percent_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_asterisk_percent;
    }
    goto done;

asterisk_pipe:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_asterisk_pipe_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_asterisk_pipe;
    }
    goto done;

percent:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_percent_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_percent;
    }
    goto done;

plus:
    index += 1;
    switch (at(buffer, index)) {
        case '=': result.tag = ZIG_TOKEN_plus_equal; index += 1; goto done;
        case '+': result.tag = ZIG_TOKEN_plus_plus; index += 1; goto done;
        case '%': goto plus_percent;
        case '|': goto plus_pipe;
        default: result.tag = ZIG_TOKEN_plus; goto done;
    }

plus_percent:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_plus_percent_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_plus_percent;
    }
    goto done;

plus_pipe:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_plus_pipe_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_plus_pipe;
    }
    goto done;

caret:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_caret_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_caret;
    }
    goto done;

identifier:
    index += 1;
    if (isIdentChar(at(buffer, index))) goto identifier;
    zig_token_keyword(sv_make(buffer + result.start, index - result.start), &result.tag);
    goto done;

builtin:
    index += 1;
    if (isIdentChar(at(buffer, index))) goto builtin;
    goto done;

backslash:
    index += 1;
    switch (at(buffer, index)) {
        case 0: result.tag = ZIG_TOKEN_invalid; goto done;
        case '\\': goto multiline_string_literal_line;
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        default: goto invalid;
    }

string_literal:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            result.tag = ZIG_TOKEN_invalid;
            goto done;
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        case '\\': goto string_literal_backslash;
        case '"': index += 1; goto done;
        default:
            if (isControlNoLf(at(buffer, index))) goto invalid;
            goto string_literal;
    }

string_literal_backslash:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        default:
            if (isControlNoLf(at(buffer, index))) goto invalid;
            goto string_literal;
    }

char_literal:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            result.tag = ZIG_TOKEN_invalid;
            goto done;
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        case '\\': goto char_literal_backslash;
        case '\'': index += 1; goto done;
        default:
            if (isControlNoLf(at(buffer, index))) goto invalid;
            goto char_literal;
    }

char_literal_backslash:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            result.tag = ZIG_TOKEN_invalid;
            goto done;
        case '\n': result.tag = ZIG_TOKEN_invalid; goto done;
        default:
            if (isControlNoLf(at(buffer, index))) goto invalid;
            goto char_literal;
    }

multiline_string_literal_line:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            goto done;
        case '\n': goto done;
        case '\r':
            if (at(buffer, index + 1) != '\n') goto invalid;
            goto done;
        default:
            if (isControlNoLfCr(at(buffer, index))) goto invalid;
            goto multiline_string_literal_line;
    }

bang:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_bang_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_bang;
    }
    goto done;

pipe:
    index += 1;
    switch (at(buffer, index)) {
        case '=': result.tag = ZIG_TOKEN_pipe_equal; index += 1; goto done;
        case '|': result.tag = ZIG_TOKEN_pipe_pipe; index += 1; goto done;
        default: result.tag = ZIG_TOKEN_pipe; goto done;
    }

equal:
    index += 1;
    switch (at(buffer, index)) {
        case '=': result.tag = ZIG_TOKEN_equal_equal; index += 1; goto done;
        case '>': result.tag = ZIG_TOKEN_equal_angle_bracket_right; index += 1; goto done;
        default: result.tag = ZIG_TOKEN_equal; goto done;
    }

minus:
    index += 1;
    switch (at(buffer, index)) {
        case '>': result.tag = ZIG_TOKEN_arrow; index += 1; goto done;
        case '=': result.tag = ZIG_TOKEN_minus_equal; index += 1; goto done;
        case '%': goto minus_percent;
        case '|': goto minus_pipe;
        default: result.tag = ZIG_TOKEN_minus; goto done;
    }

minus_percent:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_minus_percent_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_minus_percent;
    }
    goto done;

minus_pipe:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_minus_pipe_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_minus_pipe;
    }
    goto done;

angle_bracket_left:
    index += 1;
    switch (at(buffer, index)) {
        case '<': goto angle_bracket_angle_bracket_left;
        case '=': result.tag = ZIG_TOKEN_angle_bracket_left_equal; index += 1; goto done;
        default: result.tag = ZIG_TOKEN_angle_bracket_left; goto done;
    }

angle_bracket_angle_bracket_left:
    index += 1;
    switch (at(buffer, index)) {
        case '=': result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_left_equal; index += 1; goto done;
        case '|': goto angle_bracket_angle_bracket_left_pipe;
        default: result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_left; goto done;
    }

angle_bracket_angle_bracket_left_pipe:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_left_pipe;
    }
    goto done;

angle_bracket_right:
    index += 1;
    switch (at(buffer, index)) {
        case '>': goto angle_bracket_angle_bracket_right;
        case '=': result.tag = ZIG_TOKEN_angle_bracket_right_equal; index += 1; goto done;
        default: result.tag = ZIG_TOKEN_angle_bracket_right; goto done;
    }

angle_bracket_angle_bracket_right:
    index += 1;
    if (at(buffer, index) == '=') {
        result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_right_equal;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_angle_bracket_angle_bracket_right;
    }
    goto done;

period:
    index += 1;
    switch (at(buffer, index)) {
        case '.': goto period_2;
        case '*': goto period_asterisk;
        default: result.tag = ZIG_TOKEN_period; goto done;
    }

period_2:
    index += 1;
    if (at(buffer, index) == '.') {
        result.tag = ZIG_TOKEN_ellipsis3;
        index += 1;
    } else {
        result.tag = ZIG_TOKEN_ellipsis2;
    }
    goto done;

period_asterisk:
    index += 1;
    if (at(buffer, index) == '*')
        result.tag = ZIG_TOKEN_invalid_periodasterisks;
    else
        result.tag = ZIG_TOKEN_period_asterisk;
    goto done;

slash:
    index += 1;
    switch (at(buffer, index)) {
        case '/': goto line_comment_start;
        case '=': result.tag = ZIG_TOKEN_slash_equal; index += 1; goto done;
        default: result.tag = ZIG_TOKEN_slash; goto done;
    }

line_comment_start:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            goto eof;
        case '!': result.tag = ZIG_TOKEN_container_doc_comment; goto doc_comment;
        case '\n':
            index += 1;
            result.start = index;
            goto start;
        case '/': goto doc_comment_start;
        case '\r': goto expect_newline;
        default:
            if (isControlNoLfCr(at(buffer, index))) goto invalid;
            goto line_comment;
    }

doc_comment_start:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
        case '\n': result.tag = ZIG_TOKEN_doc_comment; goto done;
        case '\r':
            if (at(buffer, index + 1) == '\n') {
                result.tag = ZIG_TOKEN_doc_comment;
                goto done;
            }
            goto invalid;
        case '/': goto line_comment;
        default:
            if (isControlNoLfCr(at(buffer, index))) goto invalid;
            result.tag = ZIG_TOKEN_doc_comment;
            goto doc_comment;
    }

line_comment:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
            if (index != len) goto invalid;
            goto eof;
        case '\n':
            index += 1;
            result.start = index;
            goto start;
        case '\r': goto expect_newline;
        default:
            if (isControlNoLfCr(at(buffer, index))) goto invalid;
            goto line_comment;
    }

doc_comment:
    index += 1;
    switch (at(buffer, index)) {
        case 0:
        case '\n': goto done;
        case '\r':
            if (at(buffer, index + 1) != '\n') goto invalid;
            goto done;
        default:
            if (isControlNoLfCr(at(buffer, index))) goto invalid;
            goto doc_comment;
    }

int_:  // no advance on entry
    if (at(buffer, index) == '.') goto int_period;
    if (isNumberBodyChar(at(buffer, index))) {
        index += 1;
        goto int_;
    }
    if (at(buffer, index) == 'e' || at(buffer, index) == 'E' || at(buffer, index) == 'p' || at(buffer, index) == 'P') goto int_exponent;
    goto done;

int_exponent:
    index += 1;
    if (at(buffer, index) == '-' || at(buffer, index) == '+') {
        index += 1;
        goto float_;
    }
    goto int_;

int_period:
    index += 1;
    if (isNumberBodyChar(at(buffer, index))) {
        index += 1;
        goto float_;
    }
    if (at(buffer, index) == 'e' || at(buffer, index) == 'E' || at(buffer, index) == 'p' || at(buffer, index) == 'P') goto float_exponent;
    index -= 1;
    goto done;

float_:  // no advance on entry
    if (isNumberBodyChar(at(buffer, index))) {
        index += 1;
        goto float_;
    }
    if (at(buffer, index) == 'e' || at(buffer, index) == 'E' || at(buffer, index) == 'p' || at(buffer, index) == 'P') goto float_exponent;
    goto done;

float_exponent:
    index += 1;
    if (at(buffer, index) == '-' || at(buffer, index) == '+') {
        index += 1;
        goto float_;
    }
    goto float_;

eof:
    result.tag = ZIG_TOKEN_eof;
    result.start = index;
done:
    tokenizer->index = index;
    result.end = index;
    return result;
}

