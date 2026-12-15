#include "tcl_format_internal.h"

static size_t utf8_len(unsigned char b) {
    if (b < 0x80) return 1;
    if ((b & 0xE0) == 0xC0) return 2;
    if ((b & 0xF0) == 0xE0) return 3;
    if ((b & 0xF8) == 0xF0) return 4;
    return 1;
}

static bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

static void advance(TclFormatLexer *lexer, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        const unsigned char ch = (unsigned char)lexer->text.ptr[lexer->offset + i];
        if (ch == '\n') {
            ++lexer->cursor.line;
            lexer->cursor.col = 1;
        } else if ((ch & 0xC0) != 0x80) {
            ++lexer->cursor.col;
        }
    }
    lexer->offset += len;
}

void tcl_format_lexer_init(TclFormatLexer *lexer, StrView text, TclFormatPos start) {
    *lexer = (TclFormatLexer){.text = text, .cursor = start};
    tcl_format_lexer_next(lexer);
}

void tcl_format_lexer_push(TclFormatLexer *lexer) {
    ++lexer->braced_depth;
}

void tcl_format_lexer_pop(TclFormatLexer *lexer) {
    if (lexer->braced_depth) --lexer->braced_depth;
}

void tcl_format_lexer_next(TclFormatLexer *lexer) {
    for (;;) {
        const size_t n = lexer->text.len;
        if (lexer->offset >= n) {
            lexer->kind = TCL_FMT_TOKEN_EOF;
            lexer->value = (StrView){0};
            return;
        }
        const bool br = lexer->braced_depth != 0;
        const char c = lexer->text.ptr[lexer->offset];
        size_t len = 1;
        TclFormatTokenKind t = TCL_FMT_TOKEN_CHAR;
        if (c == '\\') {
            if (lexer->offset + 1 < n && lexer->text.ptr[lexer->offset + 1] == '\n') {
                t = TCL_FMT_TOKEN_BS_NL;
                len = 2;
            } else if (lexer->offset + 1 < n) {
                t = TCL_FMT_TOKEN_BS_SUB;
                len = 1 + utf8_len((unsigned char)(lexer->text.ptr[lexer->offset + 1]));
            } else if (br) {
                // ply's error rule: skip the character.
                advance(lexer, 1);
                continue;
            } else {
                t = TCL_FMT_TOKEN_CHAR;
            }
        } else if (br) {
            if (c == '{') {
                t = TCL_FMT_TOKEN_L_BRACE;
            } else if (c == '}') {
                t = TCL_FMT_TOKEN_R_BRACE;
            } else {
                t = TCL_FMT_TOKEN_CONTENTS;
                len = 0;
                while (lexer->offset + len < n && lexer->text.ptr[lexer->offset + len] != '{' && lexer->text.ptr[lexer->offset + len] != '}' &&
                       lexer->text.ptr[lexer->offset + len] != '\\')
                    len++;
            }
        } else {
            switch (c) {
            case '\n': t = TCL_FMT_TOKEN_NEWLINE; break;
            case ';': t = TCL_FMT_TOKEN_SEMI; break;
            case '\t':
            case '\v':
            case '\f':
            case '\r':
            case ' ':
                t = TCL_FMT_TOKEN_WS;
                len = 0;
                while (lexer->offset + len < n) {
                    const char d = lexer->text.ptr[lexer->offset + len];
                    if (d != '\t' && d != '\v' && d != '\f' && d != '\r' && d != ' ') break;
                    len++;
                }
                break;
            case '"': t = TCL_FMT_TOKEN_QUOTE; break;
            case '{':
                if (sv_starts_with(sv_tail(lexer->text, lexer->offset), SV_LIT("{*}"))) {
                    t = TCL_FMT_TOKEN_ARG_EXP;
                    len = 3;
                } else {
                    t = TCL_FMT_TOKEN_L_BRACE;
                }
                break;
            case '}': t = TCL_FMT_TOKEN_R_BRACE; break;
            case '*': t = TCL_FMT_TOKEN_STAR; break;
            case '[': t = TCL_FMT_TOKEN_L_BRACKET; break;
            case ']': t = TCL_FMT_TOKEN_R_BRACKET; break;
            case '$': t = TCL_FMT_TOKEN_DOLLAR; break;
            case '(': t = TCL_FMT_TOKEN_L_PAREN; break;
            case ')': t = TCL_FMT_TOKEN_R_PAREN; break;
            case '#': t = TCL_FMT_TOKEN_HASH; break;
            default:
                if (is_alpha(c)) {
                    t = TCL_FMT_TOKEN_ALPHA;
                    len = 0;
                    while (lexer->offset + len < n && is_alpha(lexer->text.ptr[lexer->offset + len])) len++;
                } else if (is_digit(c)) {
                    t = TCL_FMT_TOKEN_NUM;
                    len = 0;
                    while (lexer->offset + len < n && is_digit(lexer->text.ptr[lexer->offset + len])) len++;
                } else if (c == ':' && lexer->offset + 1 < n && lexer->text.ptr[lexer->offset + 1] == ':') {
                    t = TCL_FMT_TOKEN_NS_SEP;
                    len = 0;
                    while (lexer->offset + len < n && lexer->text.ptr[lexer->offset + len] == ':') len++;
                } else {
                    t = TCL_FMT_TOKEN_CHAR;
                    len = utf8_len((unsigned char)(c));
                }
            }
        }
        if (lexer->offset + len > n) len = n - lexer->offset;
        lexer->kind = t;
        lexer->position = lexer->cursor;
        lexer->value = sv_sub(lexer->text, lexer->offset, len);
        advance(lexer, len);
        return;
    }
}

static bool digits_in(StrView text, StrView digits, bool full) {
    if (full && !text.len) return false;
    for (size_t i = 0; i < text.len; ++i) {
        if (sv_find_char(digits, text.ptr[i], 0) == SV_NPOS) return false;
    }
    return true;
}

bool tcl_format_integer(StrView text, bool full) {
    if (sv_starts_with(text, SV_LIT("0b"))) return digits_in(sv_tail(text, 2), SV_LIT("01"), full);
    if (sv_starts_with(text, SV_LIT("0o"))) return digits_in(sv_tail(text, 2), SV_LIT("01234567"), full);
    if (sv_starts_with(text, SV_LIT("0x"))) return digits_in(sv_tail(text, 2), SV_LIT("0123456789abcdefABCDEF"), full);
    if (sv_starts_with(text, SV_LIT("0"))) return digits_in(sv_tail(text, 1), SV_LIT("01234567"), full);
    return digits_in(text, SV_LIT("0123456789"), full);
}

static size_t skip_digits(StrView text, size_t offset) {
    while (offset < text.len && is_digit(text.ptr[offset])) ++offset;
    return offset;
}

bool tcl_format_float(StrView text, bool full) {
    if (full && !text.len) return false;
    if (full && (sv_eq_ignore_ascii_case(text, SV_LIT("nan")) || sv_eq_ignore_ascii_case(text, SV_LIT("inf"))))
        return true;
    size_t offset = skip_digits(text, 0);
    if (offset < text.len && text.ptr[offset] == '.') ++offset;
    offset = skip_digits(text, offset);
    if (offset < text.len && (text.ptr[offset] == 'e' || text.ptr[offset] == 'E')) {
        ++offset;
        if (offset < text.len && (text.ptr[offset] == '+' || text.ptr[offset] == '-')) ++offset;
        const size_t end = skip_digits(text, offset);
        if (full && end == offset) return false;
        offset = end;
    }
    return offset == text.len;
}

bool tcl_format_boolean(StrView text) {
    return sv_eq_cstr(text, "false") || sv_eq_cstr(text, "no") || sv_eq_cstr(text, "off") ||
           sv_eq_cstr(text, "true") || sv_eq_cstr(text, "yes") || sv_eq_cstr(text, "on");
}

bool tcl_format_math_function(StrView text) {
    static const char *const names[] = {
        "abs", "acos", "asin", "atan", "atan2", "bool", "ceil", "cos", "cosh", "double", "entier",
        "exp", "floor", "fmod", "hypot", "int", "isqrt", "log", "log10", "max", "min", "pow",
        "rand", "round", "sin", "sinh", "sqrt", "srand", "tan", "tanh", "wide",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(text, names[i])) return true;
    }
    return false;
}

static bool ascii_space(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
}

static StrView unsigned_number(StrView text) {
    size_t first = 0, end = text.len;
    while (first < end && ascii_space(text.ptr[first])) ++first;
    while (end > first && ascii_space(text.ptr[end - 1])) --end;
    if (first < end && (text.ptr[first] == '+' || text.ptr[first] == '-')) ++first;
    return sv_sub(text, first, end - first);
}

static bool digit_separator(StrView text, size_t index) {
    return index && index + 1 < text.len && is_digit(text.ptr[index - 1]) && is_digit(text.ptr[index + 1]);
}

bool tcl_format_python_int(StrView text) {
    text = unsigned_number(text);
    if (!text.len) return false;
    for (size_t i = 0; i < text.len; ++i) {
        if (!is_digit(text.ptr[i]) && (text.ptr[i] != '_' || !digit_separator(text, i))) return false;
    }
    return true;
}

bool tcl_format_python_float(StrView text) {
    text = unsigned_number(text);
    if (sv_eq_ignore_ascii_case(text, SV_LIT("infinity"))) return true;
    const size_t separator = sv_find_char(text, '_', 0);
    if (separator == SV_NPOS) return !sv_eq_cstr(text, ".") && tcl_format_float(text, true);
    Str plain = STR_INIT;
    bool valid = true;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '_') str_push(&plain, text.ptr[i]);
        else if (!digit_separator(text, i)) {
            valid = false;
            break;
        }
    }
    const StrView number = str_view(&plain);
    valid = valid && !sv_eq_cstr(number, ".") && tcl_format_float(number, true);
    str_free(&plain);
    return valid;
}

static bool is_token(const TclFormatLexer *lexer, StrView spelling) {
    return lexer->kind != TCL_FMT_TOKEN_EOF && sv_eq(lexer->value, spelling);
}

static void take_token(TclFormatLexer *lexer, Str *value) {
    str_append(value, lexer->value);
    tcl_format_lexer_next(lexer);
}

TclFormatOperand tcl_format_bare_operand(TclFormatLexer *lexer, Str *value) {
    while (lexer->kind != TCL_FMT_TOKEN_EOF) {
        const size_t len = value->len;
        str_append(value, lexer->value);
        const StrView candidate = str_view(value);
        if (!tcl_format_integer(candidate, false) && !tcl_format_float(candidate, false)) {
            str_truncate(value, len);
            break;
        }
        tcl_format_lexer_next(lexer);
    }
    StrView spelling = str_view(value);
    if (tcl_format_integer(spelling, true) || tcl_format_float(spelling, true)) return TCL_FMT_OPERAND_LITERAL;
    while (lexer->kind == TCL_FMT_TOKEN_ALPHA || lexer->kind == TCL_FMT_TOKEN_NUM)
        take_token(lexer, value);
    spelling = str_view(value);
    if (tcl_format_math_function(spelling)) return TCL_FMT_OPERAND_FUNCTION;
    if (tcl_format_integer(spelling, true) || tcl_format_float(spelling, true) || tcl_format_boolean(spelling))
        return TCL_FMT_OPERAND_LITERAL;
    return TCL_FMT_OPERAND_INVALID;
}

bool tcl_format_operator(TclFormatLexer *lexer, Str *value) {
    if (is_token(lexer, SV_LIT("*")) || is_token(lexer, SV_LIT("&")) || is_token(lexer, SV_LIT("|"))) {
        take_token(lexer, value);
        if (is_token(lexer, str_view(value))) take_token(lexer, value);
        return true;
    }
    if (is_token(lexer, SV_LIT("<")) || is_token(lexer, SV_LIT(">"))) {
        take_token(lexer, value);
        if (is_token(lexer, str_view(value)) || is_token(lexer, SV_LIT("="))) take_token(lexer, value);
        return true;
    }
    if (is_token(lexer, SV_LIT("=")) || is_token(lexer, SV_LIT("!"))) {
        take_token(lexer, value);
        if (!is_token(lexer, SV_LIT("="))) return false;
        take_token(lexer, value);
        return true;
    }
    static const char *const single[] = {"/", "%", "+", "-", "^", "eq", "ne", "in", "ni"};
    for (size_t i = 0; i < sizeof(single) / sizeof(single[0]); ++i) {
        if (is_token(lexer, sv_from_cstr(single[i]))) {
            take_token(lexer, value);
            return true;
        }
    }
    str_append(value, lexer->value);
    return false;
}

bool tcl_format_unary_operator(const TclFormatLexer *lexer) {
    return is_token(lexer, SV_LIT("-")) || is_token(lexer, SV_LIT("+")) ||
           is_token(lexer, SV_LIT("~")) || is_token(lexer, SV_LIT("!"));
}

void tcl_format_skip_expr_space(TclFormatLexer *lexer) {
    while (lexer->kind == TCL_FMT_TOKEN_WS || lexer->kind == TCL_FMT_TOKEN_BS_NL ||
           lexer->kind == TCL_FMT_TOKEN_NEWLINE)
        tcl_format_lexer_next(lexer);
}
