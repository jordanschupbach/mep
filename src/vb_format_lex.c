#include "vb_format_lex.h"

#include <ctype.h>

// Reserved keywords (Microsoft's "Keywords (Visual Basic)" table), canonical spelling.
static const char *const kReserved[] = {
    "AddHandler", "AddressOf", "Alias", "And", "AndAlso", "As", "Boolean", "ByRef", "Byte",
    "ByVal", "Call", "Case", "Catch", "CBool", "CByte", "CChar", "CDate", "CDbl",
    "CDec", "Char", "CInt", "Class", "CLng", "CObj", "Const", "Continue", "CSByte",
    "CShort", "CSng", "CStr", "CType", "CUInt", "CULng", "CUShort", "Date", "Decimal",
    "Declare", "Default", "Delegate", "Dim", "DirectCast", "Do", "Double", "Each", "Else",
    "ElseIf", "End", "EndIf", "Enum", "Erase", "Error", "Event", "Exit", "False",
    "Finally", "For", "Friend", "Function", "Get", "GetType", "GetXMLNamespace", "Global", "GoSub",
    "GoTo", "Handles", "If", "Implements", "Imports", "In", "Inherits", "Integer", "Interface",
    "Is", "IsNot", "Let", "Lib", "Like", "Long", "Loop", "Me", "Mod",
    "Module", "MustInherit", "MustOverride", "MyBase", "MyClass", "NameOf", "Namespace", "Narrowing", "New",
    "Next", "Not", "Nothing", "NotInheritable", "NotOverridable", "Object", "Of", "On", "Operator",
    "Option", "Optional", "Or", "OrElse", "Overloads", "Overridable", "Overrides", "ParamArray", "Partial",
    "Private", "Property", "Protected", "Public", "RaiseEvent", "ReadOnly", "ReDim", "RemoveHandler", "Resume",
    "Return", "SByte", "Select", "Set", "Shadows", "Shared", "Short", "Single", "Static",
    "Step", "Stop", "String", "Structure", "Sub", "SyncLock", "Then", "Throw", "To",
    "True", "Try", "TryCast", "TypeOf", "UInteger", "ULong", "UShort", "Using", "Variant",
    "Wend", "When", "While", "Widening", "With", "WithEvents", "WriteOnly", "Xor",
};

// Contextual (unreserved) keywords: names elsewhere.
static const char *const kContextual[] = {
    "Aggregate", "Ansi", "Ascending", "Assembly", "Async", "Auto", "Await", "Binary", "By",
    "Compare", "Custom", "Descending", "Distinct", "Equals", "Explicit", "From", "Group", "Infer",
    "Into", "IsFalse", "IsTrue", "Iterator", "Join", "Key", "Mid", "Off", "Order",
    "Out", "Preserve", "Skip", "Strict", "Take", "Text", "Unicode", "Until", "Where",
    "Yield",
};


static int compare(StrView a, StrView b) {
    const size_t count = a.len < b.len ? a.len : b.len;
    for (size_t i = 0; i < count; ++i) {
        const int difference = tolower((unsigned char)a.ptr[i]) - tolower((unsigned char)b.ptr[i]);
        if (difference) return difference;
    }
    return (a.len > b.len) - (a.len < b.len);
}

bool vb_lex_iequals(StrView a, StrView b) {
    return a.len == b.len && compare(a, b) == 0;
}

static const char *keyword(StrView word, const char *const *words, size_t count) {
    if (!word.len || word.len > 20) return NULL;
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int order = compare(word, sv_from_cstr(words[mid]));
        if (!order) return words[mid];
        if (order < 0) hi = mid;
        else lo = mid + 1;
    }
    return NULL;
}

const char *vb_lex_reserved(StrView word) {
    return keyword(word, kReserved, sizeof(kReserved) / sizeof(kReserved[0]));
}

const char *vb_lex_keyword(StrView word) {
    const char *contextual = keyword(word, kContextual, sizeof(kContextual) / sizeof(kContextual[0]));
    return contextual ? contextual : vb_lex_reserved(word);
}

static bool ident_start(unsigned char c) { return isalpha(c) || c == '_' || c >= 0x80; }
static bool ident_char(unsigned char c) { return isalnum(c) || c == '_' || c >= 0x80; }

static void push(VbLexTokens *out, const char *source, VbLexKind kind, size_t start, size_t end,
                 int line, size_t line_start, int end_line, bool *line_blank) {
    const VbLexToken token = {kind, sv_make(source + start, end - start), line,
                              (int)(start - line_start), end_line, NULL};
    array_push(out, token);
    *line_blank = false;
}

static size_t to_eol(const char *source, size_t size, size_t start) {
    while (start < size && source[start] != '\n' && source[start] != '\r') ++start;
    return start;
}

static bool suffix_ok(StrView suffix) {
    static const char *const suffixes[] = {"s", "us", "i", "ui", "l", "ul", "d", "f", "r"};
    for (size_t i = 0; i < sizeof(suffixes) / sizeof(suffixes[0]); ++i)
        if (vb_lex_iequals(suffix, sv_from_cstr(suffixes[i]))) return true;
    return false;
}

static bool digit_ok(char base, char digit) {
    if (base == 'h') return isxdigit((unsigned char)digit) != 0;
    if (base == 'o') return digit >= '0' && digit <= '7';
    return digit == '0' || digit == '1';
}

void vb_lex(StrView source, VbLexTokens *out) {
    const char *s = source.ptr;
    const size_t n = source.len;
    const size_t first = out->len;
    array_reserve(out, first + n / 4 + 16);
    size_t i = 0;
    int line = 0;
    size_t line_start = 0;
    bool line_blank = true;
    while (i < n) {
        const unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t' || c == '\f' || c == '\v') {
            i++;
            continue;
        }
        if (c == 0xC2 && i + 1 < n && (unsigned char)s[i + 1] == 0xA0) {  // no-break space
            i += 2;
            continue;
        }
        if (c == '\r') {
            if (i + 1 < n && s[i + 1] == '\n') {
                i++;
                continue;
            }
            i++;
            continue;
        }
        if (c == '\n') {
            push(out, s, VB_LEX_NEWLINE, i, i + 1, line, line_start, line, &line_blank);
            i++;
            line++;
            line_start = i;
            line_blank = true;
            continue;
        }
        const int start_line = line;
        const size_t start_begin = line_start;
        if (c == '#' && line_blank) {
            size_t k = i + 1;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k < n && isalpha((unsigned char)s[k])) {
                const size_t e = to_eol(s, n, i);
                push(out, s, VB_LEX_DIRECTIVE, i, e, start_line, start_begin, line, &line_blank);
                i = e;
                continue;
            }
        }
        // Comments: ' and the typographic quotes U+2018 / U+2019.
        if (c == '\'' || (c == 0xE2 && i + 2 < n && (unsigned char)s[i + 1] == 0x80 &&
                          ((unsigned char)s[i + 2] == 0x98 || (unsigned char)s[i + 2] == 0x99))) {
            const size_t e = to_eol(s, n, i);
            push(out, s, VB_LEX_COMMENT, i, e, start_line, start_begin, line, &line_blank);
            i = e;
            continue;
        }
        if (c == '_' && (i + 1 >= n || !ident_char((unsigned char)s[i + 1])) &&
            (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t' || i == line_start)) {
            size_t k = i + 1;
            while (k < n && (s[k] == ' ' || s[k] == '\t')) k++;
            if (k >= n || s[k] == '\n' || s[k] == '\r' || s[k] == '\'') {
                const size_t e = to_eol(s, n, k);
                size_t end = e;
                while (end > i + 1 && (s[end - 1] == ' ' || s[end - 1] == '\t')) end--;
                push(out, s, VB_LEX_CONTINUATION, i, end, start_line, start_begin, line, &line_blank);
                i = e;
                continue;
            }
        }
        if (ident_start(c)) {
            size_t k = i + 1;
            while (k < n && ident_char((unsigned char)s[k])) k++;
            const StrView word = sv_make(s + i, k - i);
            if (vb_lex_iequals(word, SV_LIT("rem")) && (k >= n || s[k] == ' ' || s[k] == '\t' || s[k] == '\n' || s[k] == '\r')) {
                const size_t e = to_eol(s, n, i);
                push(out, s, VB_LEX_COMMENT, i, e, start_line, start_begin, line, &line_blank);
                i = e;
                continue;
            }
            if (k < n && (s[k] == '$' || s[k] == '%')) k++;  // type characters
            // After `.` / `?.` / `!` a keyword is a member name (`r.Next`, `x.Select`).
            const bool member = out->len > first && out->items[out->len - 1].kind == VB_LEX_OPERATOR &&
                                (sv_eq_cstr(out->items[out->len - 1].text, ".") || sv_eq_cstr(out->items[out->len - 1].text, "?.") || sv_eq_cstr(out->items[out->len - 1].text, "!"));
            const char *canon = (k - i == word.len && !member) ? vb_lex_reserved(word) : NULL;
            push(out, s, canon ? VB_LEX_KEYWORD : VB_LEX_IDENTIFIER, i, k, start_line, start_begin, line, &line_blank);
            out->items[out->len - 1].canon = canon;
            i = k;
            continue;
        }
        if (c == '[') {
            size_t k = i + 1;
            if (k < n && ident_start((unsigned char)s[k])) {
                while (k < n && ident_char((unsigned char)s[k])) k++;
                if (k < n && s[k] == ']') {
                    push(out, s, VB_LEX_IDENTIFIER, i, k + 1, start_line, start_begin, line, &line_blank);
                    i = k + 1;
                    continue;
                }
            }
        }
        const bool dot_number = c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]) &&
                                (out->len == first || (out->items[out->len - 1].kind != VB_LEX_IDENTIFIER && !sv_eq_cstr(out->items[out->len - 1].text, ")")));
        if (isdigit(c) || dot_number) {
            size_t k = i;
            while (k < n && (isdigit((unsigned char)s[k]) || s[k] == '_')) k++;
            if (k < n && s[k] == '.' && k + 1 < n && isdigit((unsigned char)s[k + 1])) {
                k++;
                while (k < n && (isdigit((unsigned char)s[k]) || s[k] == '_')) k++;
            }
            if (k < n && (s[k] == 'e' || s[k] == 'E')) {
                size_t m = k + 1;
                if (m < n && (s[m] == '+' || s[m] == '-')) m++;
                if (m < n && isdigit((unsigned char)s[m])) {
                    while (m < n && isdigit((unsigned char)s[m])) m++;
                    k = m;
                }
            }
            // Type suffixes: S US I UI L UL D F R, and the type characters % & @ ! #.
            if (k + 1 < n && isalpha((unsigned char)s[k]) && isalpha((unsigned char)s[k + 1]) &&
                (k + 2 >= n || !ident_char((unsigned char)s[k + 2])) && suffix_ok(sv_make(s + k, 2))) {
                k += 2;
            } else if (k < n && isalpha((unsigned char)s[k]) &&
                       (k + 1 >= n || !ident_char((unsigned char)s[k + 1])) && suffix_ok(sv_make(s + k, 1))) {
                k += 1;
            } else if (k < n && (s[k] == '%' || s[k] == '@' || s[k] == '!' || s[k] == '#')) {
                k += 1;
            }
            push(out, s, VB_LEX_NUMBER, i, k, start_line, start_begin, line, &line_blank);
            i = k;
            continue;
        }
        if (c == '&' && i + 2 < n) {
            const char b = (char)tolower((unsigned char)s[i + 1]);
            if ((b == 'h' || b == 'o' || b == 'b') && digit_ok(b, s[i + 2])) {
                size_t k = i + 2;
                while (k < n && (digit_ok(b, s[k]) || s[k] == '_')) k++;
                static const char *const kSuffixes[] = {"us", "ui", "ul", "s", "i", "l"};
                for (size_t op_index = 0; op_index < sizeof(kSuffixes) / sizeof(kSuffixes[0]); ++op_index) {
                    const char *x = kSuffixes[op_index];
                    const size_t len = strlen(x);
                    if (k + len <= n && vb_lex_iequals(sv_make(s + k, len), sv_from_cstr(x)) &&
                        (k + len >= n || !ident_char((unsigned char)s[k + len]))) {
                        k += len;
                        break;
                    }
                }
                push(out, s, VB_LEX_NUMBER, i, k, start_line, start_begin, line, &line_blank);
                i = k;
                continue;
            }
        }
        if (c == '"' || (c == '$' && i + 1 < n && s[i + 1] == '"')) {
            const bool interpolated = c == '$';
            size_t k = i + (interpolated ? 2 : 1);
            int depth = 0;  // inside an interpolation hole
            while (k < n) {
                const char d = s[k];
                if (d == '\n') {
                    line++;
                    line_start = k + 1;
                    k++;
                    continue;
                }
                if (depth == 0) {
                    if (d == '"') {
                        if (k + 1 < n && s[k + 1] == '"') {
                            k += 2;
                            continue;
                        }
                        k++;
                        break;
                    }
                    if (interpolated && d == '{') {
                        if (k + 1 < n && s[k + 1] == '{') {
                            k += 2;
                            continue;
                        }
                        depth = 1;
                    }
                    k++;
                } else {
                    if (d == '"') {
                        k++;
                        while (k < n && !(s[k] == '"' && !(k + 1 < n && s[k + 1] == '"'))) {
                            if (s[k] == '"') k++;
                            if (s[k] == '\n') {
                                line++;
                                line_start = k + 1;
                            }
                            k++;
                        }
                        if (k < n) k++;
                        continue;
                    }
                    if (d == '{') depth++;
                    if (d == '}') depth--;
                    k++;
                }
            }
            if (!interpolated && k < n && (s[k] == 'c' || s[k] == 'C') &&
                (k + 1 >= n || !ident_char((unsigned char)s[k + 1]))) {
                k++;
            }
            push(out, s, VB_LEX_STRING, i, k, start_line, start_begin, line, &line_blank);
            i = k;
            continue;
        }
        if (c == '#') {
            // A date literal: #...# on one line, of date characters.
            size_t k = i + 1;
            bool date = false;
            while (k < n && s[k] != '\n' && s[k] != '\r') {
                if (s[k] == '#') {
                    date = k > i + 1;
                    break;
                }
                const unsigned char d = (unsigned char)s[k];
                if (!(isalnum(d) || d == '/' || d == '-' || d == ':' || d == ' ' || d == '.')) break;
                k++;
            }
            if (date) {
                push(out, s, VB_LEX_STRING, i, k + 1, start_line, start_begin, line, &line_blank);
                i = k + 1;
                continue;
            }
        }
        static const char *const kOps3[] = {"<<=", ">>="};
        static const char *const kOps2[] = {"<>", "<=", ">=", "<<", ">>", ":=", "+=", "-=", "*=", "/=", "\\=", "^=", "&=", "?."};
        size_t len = 1;
        for (size_t op_index = 0; op_index < sizeof(kOps3) / sizeof(kOps3[0]); ++op_index) {
            const char *op = kOps3[op_index];
            if (n - i >= 3 && memcmp(s + i, op, 3) == 0) len = 3;
        }
        if (len == 1) {
            for (size_t op_index = 0; op_index < sizeof(kOps2) / sizeof(kOps2[0]); ++op_index) {
                const char *op = kOps2[op_index];
                if (n - i >= 2 && memcmp(s + i, op, 2) == 0) len = 2;
            }
        }
        if (len == 1 && c >= 0x80) {  // a stray non-ASCII character: keep the whole UTF-8 sequence together
            while (i + len < n && ((unsigned char)s[i + len] & 0xC0) == 0x80) len++;
        }
        push(out, s, VB_LEX_OPERATOR, i, i + len, start_line, start_begin, line, &line_blank);
        i += len;
    }
}
