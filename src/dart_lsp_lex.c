#include "dart_lsp_internal.h"
bool is_reserved(StrView w) {
    static const char *const k[] = {
        "assert", "break", "case",    "catch",   "class",  "const",   "continue", "default", "do",
        "else",   "enum",  "extends", "false",   "final",  "finally", "for",      "if",      "in",
        "is",     "new",   "null",    "rethrow", "return", "super",   "switch",   "this",    "throw",
        "true",   "try",   "var",     "void",    "while",  "with",    "await",    "yield",
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(*k); i++)
        if (sv_eq_cstr(w, k[i])) return true;
    return false;
}

const char *const dart_keywords[] = {
    "abstract", "as",       "assert",   "async",     "await",    "base",       "break",  "case",     "catch",
    "class",    "const",    "continue", "covariant", "default",  "deferred",   "do",     "dynamic",  "else",
    "enum",     "export",   "extends",  "extension", "external", "factory",    "false",  "final",    "finally",
    "for",      "Function", "get",      "hide",      "if",       "implements", "import", "in",       "interface",
    "is",       "late",     "library",  "mixin",     "new",      "null",       "on",     "operator", "part",
    "required", "rethrow",  "return",   "sealed",    "set",      "show",       "static", "super",    "switch",
    "sync",     "this",     "throw",    "true",      "try",      "typedef",    "var",    "void",     "when",
    "while",    "with",     "yield",    NULL};

// dart:core's names, for completion when the SDK's sources are not found.
const char *const dart_core_names[] = {"BigInt",
                                       "bool",
                                       "Comparable",
                                       "DateTime",
                                       "double",
                                       "Duration",
                                       "Enum",
                                       "Error",
                                       "Exception",
                                       "Function",
                                       "Future",
                                       "int",
                                       "Iterable",
                                       "Iterator",
                                       "List",
                                       "Map",
                                       "MapEntry",
                                       "Never",
                                       "Null",
                                       "num",
                                       "Object",
                                       "Pattern",
                                       "Record",
                                       "RegExp",
                                       "Runes",
                                       "Set",
                                       "Sink",
                                       "StackTrace",
                                       "Stopwatch",
                                       "Stream",
                                       "String",
                                       "StringBuffer",
                                       "Symbol",
                                       "Type",
                                       "Uri",
                                       "ArgumentError",
                                       "RangeError",
                                       "StateError",
                                       "FormatException",
                                       "UnimplementedError",
                                       "UnsupportedError",
                                       "print",
                                       "identical",
                                       "identityHashCode",
                                       NULL};

bool is_type_kind(DeclKind k) {
    return k == DK_CLASS || k == DK_MIXIN || k == DK_ENUM || k == DK_EXTENSION || k == DK_EXTTYPE || k == DK_TYPEDEF;
}

const char *kind_word(DeclKind k) {
    switch (k) {
        case DK_CLASS: return "class";
        case DK_MIXIN: return "mixin";
        case DK_ENUM: return "enum";
        case DK_EXTENSION: return "extension";
        case DK_EXTTYPE: return "type";
        case DK_TYPEDEF: return "typedef";
        case DK_FUNCTION: return "function";
        case DK_METHOD: return "method";
        case DK_GETTER: return "get";
        case DK_SETTER: return "set";
        case DK_OPERATOR: return "operator";
        case DK_CONSTRUCTOR: return "constructor";
        case DK_FIELD: return "field";
        case DK_VARIABLE: return "var";
        case DK_ENUMVALUE: return "value";
    }
    return "";
}

typedef struct {
    Arena *arena;
    StrView text;
    size_t pos;
    int line, col;
    Tokens out;
} Lexer;
static void lex_string(Lexer *x, size_t start, int line, int col, bool raw, bool interp, int depth);
static char at(Lexer *x, size_t k) {
    return x->pos + k < x->text.len ? x->text.ptr[x->pos + k] : '\0';
}
static void advance(Lexer *x) {
    if (x->pos >= x->text.len) return;
    if (x->text.ptr[x->pos] == '\n') {
        x->line++;
        x->col = 0;
    } else {
        x->col++;
    }
    x->pos++;
}
static void emit(Lexer *x, TokenKind kind, size_t start, int line, int col, bool interp) {
    Token t;
    t.kind = kind;
    t.text = sv_sub(x->text, start, x->pos - start);
    t.line = line;
    t.col = col;
    t.end_line = x->line;
    t.end_col = x->col;
    t.off = start;
    t.end_off = x->pos;
    t.interp = interp;
    arena_push(x->arena, &x->out, t);
}

// Lexes tokens; inside an interpolation (`interp`), stops at the `}` that closes it.
static void lex_tokens(Lexer *x, bool interp, int depth) {
    if (depth > 64) return; // pathologically nested interpolations
    int braces = 0;
    while (x->pos < x->text.len) {
        const char c = x->text.ptr[x->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
            advance(x);
            continue;
        }
        const size_t start = x->pos;
        const int line = x->line, col = x->col;
        if (c == '/' && at(x, 1) == '/') {
            const bool doc = at(x, 2) == '/' && at(x, 3) != '/';
            while (x->pos < x->text.len && x->text.ptr[x->pos] != '\n')
                advance(x);
            emit(x, doc ? TK_DOC : TK_COMMENT, start, line, col, interp);
            continue;
        }
        if (c == '/' && at(x, 1) == '*') {
            const bool doc = at(x, 2) == '*' && at(x, 3) != '/';
            advance(x);
            advance(x);
            int nest = 1;
            while (x->pos < x->text.len && nest > 0) {
                if (x->text.ptr[x->pos] == '/' && at(x, 1) == '*') {
                    nest++;
                    advance(x);
                } else if (x->text.ptr[x->pos] == '*' && at(x, 1) == '/') {
                    nest--;
                    advance(x);
                }
                advance(x);
            }
            emit(x, doc ? TK_DOC : TK_COMMENT, start, line, col, interp);
            continue;
        }
        if ((c == 'r' || c == 'R') && (at(x, 1) == '\'' || at(x, 1) == '"')) {
            advance(x);
            lex_string(x, start, line, col, true, interp, depth);
            continue;
        }
        if (c == '\'' || c == '"') {
            lex_string(x, start, line, col, false, interp, depth);
            continue;
        }
        if (is_ident_start((unsigned char)(c))) {
            while (x->pos < x->text.len && is_ident_char((unsigned char)(x->text.ptr[x->pos])))
                advance(x);
            emit(x, TK_IDENT, start, line, col, interp);
            continue;
        }
        if (isdigit((unsigned char)(c)) || (c == '.' && isdigit((unsigned char)(at(x, 1))))) {
            if (c == '0' && (at(x, 1) == 'x' || at(x, 1) == 'X')) {
                advance(x);
                advance(x);
                while (x->pos < x->text.len &&
                       (isxdigit((unsigned char)(x->text.ptr[x->pos])) || x->text.ptr[x->pos] == '_'))
                    advance(x);
            } else {
                while (x->pos < x->text.len) {
                    const char d = x->text.ptr[x->pos];
                    if (isdigit((unsigned char)(d)) || d == '_') {
                        advance(x);
                    } else if (d == '.' && isdigit((unsigned char)(at(x, 1)))) {
                        advance(x);
                    } else if ((d == 'e' || d == 'E') &&
                               (isdigit((unsigned char)(at(x, 1))) ||
                                ((at(x, 1) == '+' || at(x, 1) == '-') && isdigit((unsigned char)(at(x, 2)))))) {
                        advance(x);
                        advance(x);
                    } else {
                        break;
                    }
                }
            }
            emit(x, TK_NUMBER, start, line, col, interp);
            continue;
        }
        if (interp && c == '{') braces++;
        if (interp && c == '}') {
            if (braces == 0) return; // the interpolation's own `}`: the caller consumes it
            braces--;
        }
        static const char *const kOps[] = {
            ">>>=", "...?", "?..", "...", ">>>", "<<=", ">>=", "~/=", "?\?=", "==", "!=", "<=", ">=", "=>", "&&", "||",
            "??",   "?.",   "..",  "++",  "--",  "+=",  "-=",  "*=",  "/=",   "%=", "&=", "|=", "^=", "<<", ">>", "~/",
        };
        size_t len = 1;
        for (size_t oi = 0; oi < sizeof(kOps) / sizeof(*kOps); oi++) {
            const char *op = kOps[oi];
            const size_t n = strlen(op);
            if (sv_eq_cstr(sv_sub(x->text, x->pos, n), op)) {
                len = n;
                break;
            }
        }
        for (size_t k = 0; k < len; k++)
            advance(x);
        emit(x, TK_PUNCT, start, line, col, interp);
    }
}

// A string literal from its quote (x->pos), `start` at its `r` when raw. Interpolations come out as
// their own tokens between the string's pieces.
static void lex_string(Lexer *x, size_t start, int line, int col, bool raw, bool interp, int depth) {
    const char q = x->text.ptr[x->pos];
    const bool triple = at(x, 1) == q && at(x, 2) == q;
    for (int k = 0; k < (triple ? 3 : 1); k++)
        advance(x);
    size_t piece = start;
    int pl = line, pc = col;
    while (x->pos < x->text.len) {
        const char c = x->text.ptr[x->pos];
        if (!triple && c == '\n') break; // unterminated: the line ends it
        if (!raw && c == '\\') {
            advance(x);
            advance(x);
            continue;
        }
        if (c == q && (!triple || (at(x, 1) == q && at(x, 2) == q))) {
            for (int k = 0; k < (triple ? 3 : 1); k++)
                advance(x);
            break;
        }
        if (!raw && c == '$' && at(x, 1) == '{') {
            advance(x);
            advance(x);
            emit(x, TK_STRING, piece, pl, pc, interp);
            lex_tokens(x, true, depth + 1);
            piece = x->pos;
            pl = x->line;
            pc = x->col;
            if (x->pos < x->text.len && x->text.ptr[x->pos] == '}') advance(x);
            continue;
        }
        if (!raw && c == '$' && (isalpha((unsigned char)(at(x, 1))) || at(x, 1) == '_')) {
            advance(x);
            emit(x, TK_STRING, piece, pl, pc, interp);
            const size_t is = x->pos;
            const int il = x->line, ic = x->col;
            while (x->pos < x->text.len &&
                   (isalnum((unsigned char)(x->text.ptr[x->pos])) || x->text.ptr[x->pos] == '_'))
                advance(x);
            emit(x, TK_IDENT, is, il, ic, true);
            piece = x->pos;
            pl = x->line;
            pc = x->col;
            continue;
        }
        advance(x);
    }
    emit(x, TK_STRING, piece, pl, pc, interp);
}
Tokens dart_lex(Arena *a, StrView text) {
    Lexer state = {.arena = a, .text = text};
    Lexer *x = &state;
    if (sv_starts_with(text, SV_LIT("#!")))
        while (x->pos < text.len && text.ptr[x->pos] != '\n')
            advance(x);
    lex_tokens(x, false, 0);
    return x->out;
}
