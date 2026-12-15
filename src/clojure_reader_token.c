#include "clojure_reader_token.h"

// Character.isWhitespace for the ASCII range, plus the comma.
bool clj_reader_is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v' || c == ',' || (c >= 0x1c && c <= 0x1f); }

// The macros that end a token (LispReader.isTerminatingMacro: every macro
// but `#`, `'` and `%`).
bool clj_reader_is_terminating(char c) {
    switch (c) {
        case '"':
        case ';':
        case '@':
        case '^':
        case '`':
        case '~':
        case '(':
        case ')':
        case '[':
        case ']':
        case '{':
        case '}':
        case '\\': return true;
        default: return false;
    }
}

bool clj_reader_is_digit(char c) { return c >= '0' && c <= '9'; }
// Every reader macro character (LispReader.isMacro), terminating or not.
bool clj_reader_is_macro(char c) { return clj_reader_is_terminating(c) || c == '#' || c == '\'' || c == '%'; }
bool clj_reader_is_closer(char c) { return c == ')' || c == ']' || c == '}'; }

int clj_reader_digit_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'z') return c - 'a' + 10;
    if (c >= 'A' && c <= 'Z') return c - 'A' + 10;
    return 99;
}

size_t clj_reader_skip_ws(StrView source, size_t at) {
    while (at < source.len && clj_reader_is_ws(source.ptr[at])) at++;
    return at;
}

size_t clj_reader_token_end(StrView source, size_t at, bool number) {
    if (at < source.len) at++;
    while (at < source.len) {
        char c = source.ptr[at];
        if (clj_reader_is_ws(c) || (number ? clj_reader_is_macro(c) : clj_reader_is_terminating(c))) break;
        at++;
    }
    return at;
}

void clj_reader_line_col(const size_t *starts, size_t count, size_t offset, int *line, int *column) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (starts[mid] <= offset) lo = mid + 1;
        else hi = mid;
    }
    size_t row = lo - 1;  // The reader always records the first line at offset zero.
    *line = (int)row;
    *column = (int)(offset - starts[row]);
}

// LispReader.symbolPat, [:]?([\D&&[^/]].*/)?(/|[\D&&[^/]][^/]*).
static bool symbol_name(StrView s, size_t start) {
    if (start >= s.len) return false;
    if (s.ptr[start] == '/') return start == s.len - 1;
    return !clj_reader_is_digit(s.ptr[start]) && sv_find_char(s, '/', start) == SV_NPOS;
}

static bool matches_symbol_body(StrView s, size_t start) {
    if (symbol_name(s, start)) return true;
    if (start >= s.len || clj_reader_is_digit(s.ptr[start]) || s.ptr[start] == '/') return false;
    for (size_t k = s.len; k-- > start + 1;) {
        if (s.ptr[k] == '/' && symbol_name(s, k + 1)) return true;
        if (s.ptr[k - 1] == '/' && symbol_name(s, k)) return true;
    }
    return false;
}

bool clj_reader_match_symbol(StrView s) {
    size_t start = 0;
    if (s.len && s.ptr[0] == ':' && matches_symbol_body(s, 1)) start = 1;
    else if (!matches_symbol_body(s, 0)) return false;

    // The regex captures the longest possible namespace, including its slash.
    for (size_t k = s.len; k-- > start + 1;) {
        if (s.ptr[k] == '/' && symbol_name(s, k + 1)) {
            if (s.ptr[k - 1] == ':') return false;
            break;
        }
    }
    return s.ptr[s.len - 1] != ':' && sv_find(s, SV_LIT("::"), 1) == SV_NPOS;
}

static Str invalid_number(StrView token) {
    Str error = str_from_cstr("Invalid number: ");
    str_append(&error, token);
    return error;
}

// LispReader.matchNumber: "" if `s` is a valid number, else the error message.
Str clj_reader_number_error(StrView s) {
    size_t i = 0;
    const size_t n = s.len;
    if (i < n && (s.ptr[i] == '+' || s.ptr[i] == '-')) i++;
    // intPat
    {
        size_t j = i;
        StrView digits = {0};
        int radix = 10;
        bool matched = false, bad_octalish = false;
        if (j < n && s.ptr[j] == '0' && (j + 1 == n || (j + 2 == n && s.ptr[j + 1] == 'N'))) {
            return (Str){0};
        }
        if (j + 1 < n && s.ptr[j] == '0' && (s.ptr[j + 1] == 'x' || s.ptr[j + 1] == 'X')) {
            size_t k = j + 2;
            while (k < n && clj_reader_digit_value(s.ptr[k]) < 16) k++;
            if (k > j + 2 && (k == n || (k + 1 == n && s.ptr[k] == 'N'))) {
                matched = true;
                radix = 16;
                digits = sv_make(s.ptr + (j + 2), k - j - 2);
            }
        }
        if (!matched && j < n && s.ptr[j] == '0') {
            size_t k = j + 1;
            while (k < n && s.ptr[k] >= '0' && s.ptr[k] <= '7') k++;
            if (k > j + 1 && (k == n || (k + 1 == n && s.ptr[k] == 'N'))) {
                matched = true;
                radix = 8;
                digits = sv_make(s.ptr + (j + 1), k - j - 1);
            } else {
                size_t m = j + 1;
                while (m < n && clj_reader_is_digit(s.ptr[m])) m++;
                if (m > j + 1 && (m == n || (m + 1 == n && s.ptr[m] == 'N'))) bad_octalish = true;
            }
        }
        if (!matched && !bad_octalish && j < n && s.ptr[j] >= '1' && s.ptr[j] <= '9') {
            size_t k = j;
            while (k < n && clj_reader_is_digit(s.ptr[k])) k++;
            if (k == n || (k + 1 == n && s.ptr[k] == 'N')) {
                matched = true;
                digits = sv_make(s.ptr + j, k - j);
            } else if ((k - j == 1 || k - j == 2) && k < n && (s.ptr[k] == 'r' || s.ptr[k] == 'R')) {
                size_t m = k + 1;
                while (m < n && (clj_reader_is_digit(s.ptr[m]) || (s.ptr[m] >= 'a' && s.ptr[m] <= 'z') || (s.ptr[m] >= 'A' && s.ptr[m] <= 'Z'))) m++;
                if (m > k + 1 && m == n) {
                    // A trailing N is one of the digits here, as the regex reads it.
                    matched = true;
                    radix = s.ptr[j] - '0';
                    if (k - j == 2) radix = radix * 10 + s.ptr[j + 1] - '0';
                    digits = sv_make(s.ptr + k + 1, n - k - 1);
                }
            }
        }
        if (bad_octalish) return invalid_number(s);
        if (matched) {
            if (radix > 36) return str_from_cstr("Radix out of range");
            for (size_t d = 0; d < digits.len; d++) {
                if (clj_reader_digit_value(digits.ptr[d]) >= radix) {
                    Str error = str_from_cstr("For input string: \"");
                    str_append(&error, digits);
                    str_push(&error, '"');
                    if (radix != 10) str_appendf(&error, " under radix %d", radix);
                    return error;
                }
            }
            return (Str){0};
        }
    }
    // floatPat: [-+]?[0-9]+(\.[0-9]*)?([eE][-+]?[0-9]+)?(M)?
    {
        size_t j = i;
        size_t k = j;
        while (k < n && clj_reader_is_digit(s.ptr[k])) k++;
        if (k > j) {
            if (k < n && s.ptr[k] == '.') {
                k++;
                while (k < n && clj_reader_is_digit(s.ptr[k])) k++;
            }
            if (k < n && (s.ptr[k] == 'e' || s.ptr[k] == 'E')) {
                size_t m = k + 1;
                if (m < n && (s.ptr[m] == '+' || s.ptr[m] == '-')) m++;
                const size_t ds = m;
                while (m < n && clj_reader_is_digit(s.ptr[m])) m++;
                if (m > ds) k = m;
            }
            if (k < n && s.ptr[k] == 'M') k++;
            if (k == n) return (Str){0};
        }
    }
    // ratioPat: [-+]?[0-9]+/[0-9]+
    {
        size_t j = i;
        size_t k = j;
        while (k < n && clj_reader_is_digit(s.ptr[k])) k++;
        if (k > j && k < n && s.ptr[k] == '/') {
            size_t m = k + 1;
            while (m < n && clj_reader_is_digit(s.ptr[m])) m++;
            if (m > k + 1 && m == n) {
                const StrView den = sv_make(s.ptr + k + 1, n - k - 1);
                size_t d = 0;
                while (d < den.len && den.ptr[d] == '0') d++;
                if (d == den.len) return str_from_cstr("Divide by zero");
                return (Str){0};
            }
        }
    }
    return invalid_number(s);
}

typedef struct Literal {
    StrView source;
    size_t at;
    CljLiteralError emit;
    void *ctx;
} Literal;

static void literal_error(Literal *lit, size_t start, size_t end, const char *code, Str message) {
    lit->emit(lit->ctx, start, end, code, str_view(&message));
    str_free(&message);
}

static Str error_with_suffix(const char *prefix, StrView suffix) {
    Str message = str_from_cstr(prefix);
    str_append(&message, suffix);
    return message;
}

static void string_error_byte(Literal *lit, size_t start, size_t end, const char *prefix, char byte) {
    literal_error(lit, start, end, "string-escape", error_with_suffix(prefix, sv_make(&byte, 1)));
}

// Preserve Java's individual UTF-16 code units, including surrogate escapes.
static void append_code_unit(Str *value, unsigned code) {
    if (code < 0x80) {
        str_push(value, (char)code);
    } else if (code < 0x800) {
        str_push(value, (char)(0xc0 | (code >> 6)));
        str_push(value, (char)(0x80 | (code & 0x3f)));
    } else {
        str_push(value, (char)(0xe0 | (code >> 12)));
        str_push(value, (char)(0x80 | ((code >> 6) & 0x3f)));
        str_push(value, (char)(0x80 | (code & 0x3f)));
    }
}

static bool escape_boundary(const Literal *lit) {
    return lit->at == lit->source.len || clj_reader_is_ws(lit->source.ptr[lit->at]) ||
           clj_reader_is_macro(lit->source.ptr[lit->at]);
}

static void string_unicode(Literal *lit, size_t start, Str *value) {
    if (lit->at == lit->source.len) {
        literal_error(lit, start, lit->at, "string-escape", str_from_cstr("Invalid unicode escape: \\u"));
        return;
    }
    char first = lit->source.ptr[lit->at];
    if (clj_reader_digit_value(first) >= 16) {
        string_error_byte(lit, start, lit->at + 1, "Invalid unicode escape: \\u", first);
        return;
    }
    unsigned code = 0;
    for (int count = 0; count < 4; count++) {
        if (escape_boundary(lit)) {
            Str message = {0};
            str_appendf(&message, "Invalid character length: %d, should be: 4", count);
            literal_error(lit, start, lit->at, "string-escape", message);
            return;
        }
        char c = lit->source.ptr[lit->at];
        int digit = clj_reader_digit_value(c);
        if (digit >= 16) {
            string_error_byte(lit, start, lit->at + 1, "Invalid digit: ", c);
            return;
        }
        code = code * 16 + (unsigned)digit;
        lit->at++;
    }
    append_code_unit(value, code);
}

static void string_octal(Literal *lit, size_t start, char first, Str *value) {
    if (first > '7') {
        string_error_byte(lit, start, lit->at, "Invalid digit: ", first);
        return;
    }
    unsigned code = (unsigned)(first - '0');
    for (int count = 1; count < 3 && !escape_boundary(lit); count++) {
        char c = lit->source.ptr[lit->at];
        if (c < '0' || c > '7') {
            string_error_byte(lit, start, lit->at + 1, "Invalid digit: ", c);
            return;
        }
        code = code * 8 + (unsigned)(c - '0');
        lit->at++;
    }
    if (code > 0377) {
        literal_error(lit, start, lit->at, "string-escape",
                      str_from_cstr("Octal escape sequence must be in range [0, 377]."));
    }
    append_code_unit(value, code);
}

Str clj_reader_string(StrView source, size_t *cursor, CljLiteralError emit, void *ctx) {
    size_t start = *cursor;
    Literal lit = {source, start + 1, emit, ctx};
    Str value = {0};
    while (lit.at < source.len && source.ptr[lit.at] != '"') {
        size_t escape = lit.at;
        char c = source.ptr[lit.at++];
        if (c != '\\') {
            str_push(&value, c);
            continue;
        }
        if (lit.at == source.len) break;
        c = source.ptr[lit.at++];
        switch (c) {
        case 't': str_push(&value, '\t'); break;
        case 'r': str_push(&value, '\r'); break;
        case 'n': str_push(&value, '\n'); break;
        case '\\': str_push(&value, '\\'); break;
        case '"': str_push(&value, '"'); break;
        case 'b': str_push(&value, '\b'); break;
        case 'f': str_push(&value, '\f'); break;
        case 'u': string_unicode(&lit, escape, &value); break;
        default:
            if (clj_reader_is_digit(c)) string_octal(&lit, escape, c, &value);
            else string_error_byte(&lit, escape, lit.at, "Unsupported escape character: \\", c);
            break;
        }
    }
    if (lit.at == source.len) emit(ctx, start, start + 1, "eof-string", SV_LIT("EOF while reading string"));
    else lit.at++;
    *cursor = lit.at;
    return value;
}

static Str character_error(StrView token) {
    if (token.len == 1) return (Str){0};
    unsigned char lead = (unsigned char)token.ptr[0];
    size_t len = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
    if (len > 1 && token.len == len) return (Str){0};
    static const char *const names[] = {"newline", "space", "tab", "backspace", "formfeed", "return"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (sv_eq_cstr(token, names[i])) return (Str){0};
    }

    bool unicode = token.ptr[0] == 'u';
    if (!unicode && token.ptr[0] != 'o') return error_with_suffix("Unsupported character: \\", token);
    if (unicode && token.len != 5) return error_with_suffix("Invalid unicode character: \\", token);
    if (!unicode && token.len > 4) {
        Str message = {0};
        str_appendf(&message, "Invalid octal escape sequence length: %zu", token.len - 1);
        return message;
    }

    int radix = unicode ? 16 : 8;
    int code = 0;
    for (size_t i = 1; i < token.len; i++) {
        int digit = clj_reader_digit_value(token.ptr[i]);
        if (digit >= radix) return error_with_suffix("Invalid digit: ", sv_make(token.ptr + i, 1));
        code = code * radix + digit;
    }
    if (unicode && code >= 0xd800 && code <= 0xdfff) {
        return error_with_suffix("Invalid character constant: \\", token);
    }
    if (!unicode && code > 0377) return str_from_cstr("Octal escape sequence must be in range [0, 377].");
    return (Str){0};
}

bool clj_reader_character(StrView source, size_t *cursor, CljLiteralError emit, void *ctx) {
    size_t start = *cursor;
    size_t token_start = start + 1;
    if (token_start == source.len) {
        *cursor = token_start;
        emit(ctx, start, token_start, "invalid-character", SV_LIT("EOF while reading character"));
        return false;
    }
    size_t end = clj_reader_token_end(source, token_start, false);
    *cursor = end;
    Str error = character_error(sv_make(source.ptr + token_start, end - token_start));
    if (!error.len) return true;
    Literal lit = {source, end, emit, ctx};
    literal_error(&lit, start, end, "invalid-character", error);
    return false;
}

// The java.util.regex.Pattern errors a pattern most often has, in its
// wording: an unclosed group or class, a stray `)`, a quantifier with
// nothing to repeat.
static Str pattern_error(StrView p) {
    const size_t n = p.len;
    int groups = 0;
    bool in_class = false;
    size_t class_start = 0;
    int class_depth = 0;
    for (size_t k = 0; k < n; k++) {
        const char c = p.ptr[k];
        if (c == '\\') {
            if (k + 1 < n && p.ptr[k + 1] == 'Q') {  // \Q...\E is literal
                const size_t e = sv_find(p, SV_LIT("\\E"), k + 2);
                if (e == SV_NPOS) return (Str){0};
                k = e + 1;
                continue;
            }
            k++;
            continue;
        }
        if (in_class) {
            if (c == '[') class_depth++;
            if (c == ']' && k > class_start + 1 && !(k == class_start + 2 && p.ptr[class_start + 1] == '^')) {
                if (--class_depth == 0) in_class = false;
            }
            continue;
        }
        switch (c) {
            case '[':
                in_class = true;
                class_start = k;
                class_depth = 1;
                break;
            case '(': groups++; break;
            case ')':
                if (groups == 0) {
                    Str error = str_from_cstr("Unmatched closing ')'");
                    if (k > 0) str_appendf(&error, " near index %zu", k - 1);
                    return error;
                }
                groups--;
                break;
            case '*':
            case '+':
            case '?':
                if (k == 0 || p.ptr[k - 1] == '(' || p.ptr[k - 1] == '|') {
                    if (c == '?' && k > 0 && p.ptr[k - 1] == '(') break;  // (?:...), (?i)
                    Str error = {0};
                    str_appendf(&error, "Dangling meta character '%c' near index %zu", c, k);
                    return error;
                }
                break;
            default: break;
        }
    }
    Str error = {0};
    if (in_class) str_appendf(&error, "Unclosed character class near index %zu", n - 1);
    else if (groups > 0) str_appendf(&error, "Unclosed group near index %zu", n);
    return error;
}

void clj_reader_regex(StrView source, size_t *cursor, CljLiteralError emit, void *ctx) {
    size_t start = *cursor;
    size_t at = start + 2;
    while (at < source.len && source.ptr[at] != '"') {
        if (source.ptr[at] == '\\') at++;
        if (at < source.len) at++;
    }
    if (at == source.len) {
        emit(ctx, start, start + 2, "eof-regex", SV_LIT("EOF while reading regex"));
    } else {
        Str error = pattern_error(sv_make(source.ptr + start + 2, at - start - 2));
        at++;
        if (error.len) emit(ctx, start, at, "regex", str_view(&error));
        str_free(&error);
    }
    *cursor = at;
}

static CljForm dispatch_form(char c) {
    switch (c) {
    case '^': return CLJ_FORM_META;
    case '\'': return CLJ_FORM_VAR;
    case '=': return CLJ_FORM_READ_EVAL;
    case '"': return CLJ_FORM_REGEX;
    case '(': return CLJ_FORM_FN;
    case '{': return CLJ_FORM_SET;
    case '!': return CLJ_FORM_COMMENT;
    case '<': return CLJ_FORM_UNREADABLE;
    case '_': return CLJ_FORM_DISCARD;
    case '?': return CLJ_FORM_READ_COND;
    case ':': return CLJ_FORM_NS_MAP;
    case '#': return CLJ_FORM_SYMBOLIC;
    default: return CLJ_FORM_TAGGED;
    }
}

CljFormStart clj_reader_form_start(StrView source, size_t at, bool in_fn) {
    if (at >= source.len) return (CljFormStart){CLJ_FORM_EOF, 0};
    char c = source.ptr[at];
    char next = at + 1 < source.len ? source.ptr[at + 1] : '\0';
    switch (c) {
    case ';': return (CljFormStart){CLJ_FORM_COMMENT, 1};
    case ')':
    case ']':
    case '}': return (CljFormStart){CLJ_FORM_CLOSER, 1};
    case '(': return (CljFormStart){CLJ_FORM_LIST, 1};
    case '[': return (CljFormStart){CLJ_FORM_VECTOR, 1};
    case '{': return (CljFormStart){CLJ_FORM_MAP, 1};
    case '"': return (CljFormStart){CLJ_FORM_STRING, 1};
    case '\'': return (CljFormStart){CLJ_FORM_QUOTE, 1};
    case '`': return (CljFormStart){CLJ_FORM_SYNTAX_QUOTE, 1};
    case '~':
        if (next == '@') return (CljFormStart){CLJ_FORM_UNQUOTE_SPLICING, 2};
        return (CljFormStart){CLJ_FORM_UNQUOTE, 1};
    case '@': return (CljFormStart){CLJ_FORM_DEREF, 1};
    case '^': return (CljFormStart){CLJ_FORM_META, 1};
    case '\\': return (CljFormStart){CLJ_FORM_CHARACTER, 1};
    case '#': return (CljFormStart){dispatch_form(next), 2};
    default: break;
    }
    if (clj_reader_is_digit(c) || ((c == '+' || c == '-') && clj_reader_is_digit(next))) {
        return (CljFormStart){CLJ_FORM_NUMBER, 0};
    }
    if (c == '%' && in_fn) return (CljFormStart){CLJ_FORM_ARG, 0};
    return (CljFormStart){CLJ_FORM_ATOM, 0};
}

bool clj_reader_column_zero_definition(StrView source, size_t at, size_t open, size_t top) {
    if (at <= open || at == 0 || at >= source.len || source.ptr[at] != '(' || source.ptr[at - 1] != '\n') {
        return false;
    }
    if (top != 0 && source.ptr[top - 1] != '\n') return false;
    StrView tail = sv_make(source.ptr + at + 1, source.len - at - 1);
    return sv_starts_with(tail, SV_LIT("def")) || sv_starts_with(tail, SV_LIT("ns "));
}

size_t clj_reader_skip_nested(StrView source, size_t at) {
    size_t nesting = 1;
    while (at < source.len && nesting > 0) {
        char c = source.ptr[at++];
        if (c == '(' || c == '[' || c == '{') nesting++;
        if (clj_reader_is_closer(c)) nesting--;
    }
    return at;
}

struct CljCloser {
    const CljCloser *outer;
    char byte;
};

static void unmatched_delimiter(StrView source, size_t at, const CljReaderHooks *hooks) {
    Str message = error_with_suffix("Unmatched delimiter: ", sv_make(source.ptr + at, 1));
    hooks->error(hooks->ctx, at, at + 1, "unmatched-delimiter", str_view(&message));
    str_free(&message);
}

static int next_form(const CljReaderHooks *hooks) {
    int node;
    do {
        node = hooks->read_one(hooks->ctx);
    } while (node == CLJ_READ_NOTHING);
    return node;
}

void clj_reader_run(StrView source, size_t *cursor, const CljReaderHooks *hooks,
                    void (*emit_top)(void *ctx, int node)) {
    for (;;) {
        int node = next_form(hooks);
        if (node == CLJ_READ_EOF) return;
        if (node == CLJ_READ_CLOSER) {
            unmatched_delimiter(source, *cursor, hooks);
            (*cursor)++;
        } else if (node >= 0) {
            emit_top(hooks->ctx, node);
        }
    }
}

int clj_reader_operand(CljReaderNesting *nesting, int max_depth, StrView source, const size_t *cursor,
                       size_t start, size_t width, const CljReaderHooks *hooks) {
    if (nesting->depth >= max_depth) {
        hooks->error(hooks->ctx, start, start + width, "too-deep", SV_LIT("Form nested too deeply"));
        return CLJ_READ_EOF;
    }
    nesting->depth++;
    int node = next_form(hooks);
    nesting->depth--;
    if (node == CLJ_READ_EOF) {
        hooks->error(hooks->ctx, start, start + width, "eof", SV_LIT("EOF while reading"));
    } else if (node == CLJ_READ_CLOSER) {
        unmatched_delimiter(source, *cursor, hooks);
        node = CLJ_READ_EOF;
    }
    return node;
}

static bool outer_expects(const CljCloser *outer, char byte) {
    for (; outer; outer = outer->outer) {
        if (outer->byte == byte) return true;
    }
    return false;
}

static void collection_eof(size_t start, size_t width, const CljReaderHooks *hooks) {
    Str message = {0};
    str_appendf(&message, "EOF while reading, starting at line %d", hooks->line_of(hooks->ctx, start) + 1);
    hooks->error(hooks->ctx, start, start + width, "eof", str_view(&message));
    str_free(&message);
}

void clj_reader_collection(CljReaderNesting *nesting, int max_depth, StrView source, size_t *cursor,
                           size_t start, size_t width, char close, int node, bool conditional,
                           const CljReaderHooks *hooks) {
    if (nesting->depth == 0) nesting->top_start = start;
    *cursor = start + width;
    if (nesting->depth >= max_depth) {
        hooks->error(hooks->ctx, start, *cursor, "too-deep", SV_LIT("Form nested too deeply"));
        *cursor = clj_reader_skip_nested(source, *cursor);
        return;
    }

    CljCloser frame = {nesting->closers, close};
    nesting->closers = &frame;
    nesting->depth++;
    while (!nesting->unwinding) {
        *cursor = clj_reader_skip_ws(source, *cursor);
        if (*cursor == source.len) {
            nesting->eof_in_collection = true;
            collection_eof(start, width, hooks);
            break;
        }
        char c = source.ptr[*cursor];
        if (c == close) {
            (*cursor)++;
            break;
        }
        if (clj_reader_is_closer(c)) {
            unmatched_delimiter(source, *cursor, hooks);
            if (outer_expects(frame.outer, c)) break;
            (*cursor)++;
            continue;
        }
        if (nesting->recover_col0 && clj_reader_column_zero_definition(source, *cursor, start, nesting->top_start)) {
            collection_eof(start, width, hooks);
            nesting->unwinding = true;
            break;
        }
        int child = hooks->read_one(hooks->ctx);
        if (child < 0) continue;
        hooks->adopt(hooks->ctx, node, child);
        if (conditional && hooks->check_feature(hooks->ctx, node, child)) conditional = false;
    }
    nesting->closers = frame.outer;
    nesting->depth--;
    if (nesting->depth == 0) nesting->unwinding = false;
}
