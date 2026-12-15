#include "c_ast_lex.h"

// The reserved words this parser knows. C23's own new keywords that are
// spelled like ordinary identifiers -- `bool`, `true`, `false`,
// `nullptr`, `alignas`, `static_assert`, `thread_local`, `constexpr` --
// are deliberately NOT here: in the C99 and C11 code that makes up most
// of the world they are macros from <stdbool.h>/<stdalign.h>, and code
// predating those headers defines its own (`typedef enum { false, true }
// bool;` is real, and making `bool` a keyword would report it as a
// syntax error). They live in the server's vocabulary instead, where
// being wrong about one costs a missing completion rather than a false
// error. `_Bool`, `_Static_assert` and friends have no such problem and
// are keywords here.
static const char *const keywords[] = {
    "_Alignas", "_Alignof", "_Atomic", "_BitInt", "_Bool",
    "_Complex", "_Decimal128", "_Decimal32", "_Decimal64", "_Float128",
    "_Float16", "_Float32", "_Float32x", "_Float64", "_Float64x",
    "_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
    "__alignof", "__alignof__", "__asm", "__asm__", "__attribute",
    "__attribute__", "__builtin_choose_expr", "__builtin_offsetof", "__builtin_types_compatible_p", "__builtin_va_arg",
    "__cdecl", "__complex__", "__const", "__const__", "__declspec",
    "__extension__", "__fastcall", "__float128", "__forceinline", "__imag__",
    "__inline", "__inline__", "__int128", "__label__", "__real__",
    "__restrict", "__restrict__", "__signed", "__signed__", "__stdcall",
    "__thiscall", "__thread", "__typeof", "__typeof__", "__typeof_unqual",
    "__vectorcall", "__volatile", "__volatile__", "asm", "auto",
    "break", "case", "char", "const", "continue",
    "default", "do", "double", "else", "enum",
    "extern", "float", "for", "goto", "if",
    "inline", "int", "long", "register", "restrict",
    "return", "short", "signed", "sizeof", "static",
    "struct", "switch", "typedef", "typeof", "union",
    "unsigned", "void", "volatile", "while",
};

// Punctuators, longest first so the scan is a plain prefix match.
static const char *const punctuators[] = {
    "...", "<<=", ">>=", "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "*=", "/=",
    "%=",  "+=",  "-=",  "&=", "^=", "|=", "##", "[",  "]",  "(",  ")",  "{",  "}",  ".",  "&",  "*",
    "+",   "-",   "~",   "!",  "/",  "%",  "<",  ">",  "^",  "|",  "?",  ":",  ";",  "=",  ",",  "#",
};

size_t c_ast_punctuator_length(StrView source) {
    for (size_t i = 0; i < sizeof punctuators / sizeof punctuators[0]; i++) {
        const StrView punct = sv_from_cstr(punctuators[i]);
        if (sv_starts_with(source, punct)) return punct.len;
    }
    return 0;
}

static const char *const type_keywords[] = {
    "_Atomic", "_BitInt", "_Bool", "_Complex", "_Decimal128", "_Decimal32",
    "_Decimal64", "_Float128", "_Float16", "_Float32", "_Float32x", "_Float64",
    "_Float64x", "_Imaginary", "__complex__", "__float128", "__int128", "__signed",
    "__signed__", "__typeof", "__typeof__", "__typeof_unqual", "char", "double",
    "enum", "float", "int", "long", "short", "signed",
    "struct", "typeof", "union", "unsigned", "void",
};

static const char *const qualifiers[] = {
    "_Atomic", "_Noreturn", "_Thread_local", "__cdecl", "__const", "__const__",
    "__extension__", "__fastcall", "__forceinline", "__inline", "__inline__", "__restrict",
    "__restrict__", "__stdcall", "__thiscall", "__thread", "__vectorcall", "__volatile",
    "__volatile__", "auto", "const", "extern", "inline", "register",
    "restrict", "static", "typedef", "volatile",
};

static bool has_word(StrView name, const char *const *words, size_t count) {
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int order = sv_cmp(name, sv_from_cstr(words[mid]));
        if (!order) return true;
        if (order < 0) hi = mid;
        else lo = mid + 1;
    }
    return false;
}

bool c_ast_keyword(StrView name) {
    return has_word(name, keywords, sizeof keywords / sizeof keywords[0]);
}

bool c_ast_type_keyword(StrView name) {
    return has_word(name, type_keywords, sizeof type_keywords / sizeof type_keywords[0]);
}

bool c_ast_qualifier(StrView name) {
    return has_word(name, qualifiers, sizeof qualifiers / sizeof qualifiers[0]);
}


bool c_ast_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}

static bool digit(unsigned char c) { return c >= '0' && c <= '9'; }

bool c_ast_ident_char(unsigned char c) { return c_ast_ident_start(c) || digit(c); }

static bool space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r'; }

typedef struct Lexer {
    const CAstSource *source;
    StrView text;
    const CAstLexCallbacks *callbacks;
    size_t cursor, directive_end;
    int directive;
} Lexer;

static CAstLexSpan span(const Lexer *lexer, size_t from, size_t to) {
    CAstLexSpan result;
    c_ast_source_position(lexer->source, from, &result.start);
    c_ast_source_position(lexer->source, to, &result.end);
    return result;
}

static StrView slice(const Lexer *lexer, size_t from) {
    return sv_sub(lexer->text, from, lexer->cursor - from);
}

static void emit(const Lexer *lexer, CAstTokenKind kind, size_t from, bool unterminated) {
    lexer->callbacks->token(lexer->callbacks->context, (CAstLexToken){
        .kind = kind, .text = slice(lexer, from), .span = span(lexer, from, lexer->cursor),
        .directive = kind == C_AST_END ? -1 : lexer->directive, .unterminated = unterminated,
    });
}

static void error(const Lexer *lexer, size_t from, const char *code, StrView message) {
    // Directive bodies may contain prose, including unmatched quotes.
    if (lexer->directive < 0 && lexer->callbacks->error) {
        lexer->callbacks->error(lexer->callbacks->context, span(lexer, from, lexer->cursor), code, message);
    }
}

static void scan_comment(Lexer *lexer, bool own_line) {
    const size_t from = lexer->cursor;
    const bool block = lexer->text.ptr[from + 1] == '*';
    if (block) {
        lexer->cursor += 2;
        const size_t close = sv_find(lexer->text, SV_LIT("*/"), lexer->cursor);
        if (close == SV_NPOS) {
            lexer->cursor = lexer->text.len;
            error(lexer, from, "unterminated-comment", SV_LIT("Comment is never closed (missing `*/`)"));
        } else {
            lexer->cursor = close + 2;
        }
    } else {
        const size_t end = sv_find_char(lexer->text, '\n', from);
        lexer->cursor = end == SV_NPOS ? lexer->text.len : end;
    }
    if (lexer->callbacks->comment) {
        lexer->callbacks->comment(lexer->callbacks->context, span(lexer, from, lexer->cursor),
                                  slice(lexer, from), block, own_line);
    }
}

static void scan_quoted(Lexer *lexer, size_t from, char quote) {
    lexer->cursor++;
    bool closed = false;
    while (lexer->cursor < lexer->text.len) {
        const char c = lexer->text.ptr[lexer->cursor];
        if (c == '\n') break;
        if (c == '\\' && lexer->cursor + 1 < lexer->text.len) {
            lexer->cursor += 2;
            continue;
        }
        lexer->cursor++;
        if (c == quote) {
            closed = true;
            break;
        }
    }
    if (!closed) {
        if (quote == '"') error(lexer, from, "unterminated-string", SV_LIT("String literal is never closed"));
        else error(lexer, from, "unterminated-char", SV_LIT("Character constant is never closed"));
    }
    emit(lexer, quote == '"' ? C_AST_STRING : C_AST_CHAR, from, !closed);
}

static void scan_number(Lexer *lexer, size_t from) {
    lexer->cursor++;
    while (lexer->cursor < lexer->text.len) {
        const char c = lexer->text.ptr[lexer->cursor];
        const char previous = lexer->text.ptr[lexer->cursor - 1];
        const bool exponent = (c == '+' || c == '-') &&
                              (previous == 'e' || previous == 'E' || previous == 'p' || previous == 'P');
        if (!c_ast_ident_char((unsigned char)c) && c != '.' && !exponent) break;
        lexer->cursor++;
    }
    emit(lexer, C_AST_NUMBER, from, false);
}

static bool literal_prefix(StrView word) {
    return sv_eq_cstr(word, "L") || sv_eq_cstr(word, "u") || sv_eq_cstr(word, "U") || sv_eq_cstr(word, "u8");
}

static void scan_token(Lexer *lexer) {
    const size_t from = lexer->cursor;
    const StrView text = lexer->text;
    const unsigned char c = (unsigned char)text.ptr[from];
    if (c_ast_ident_start(c)) {
        do {
            lexer->cursor++;
        } while (lexer->cursor < text.len && c_ast_ident_char((unsigned char)text.ptr[lexer->cursor]));
        const StrView word = slice(lexer, from);
        const char next = lexer->cursor < text.len ? text.ptr[lexer->cursor] : 0;
        if ((next == '"' || next == '\'') && literal_prefix(word)) scan_quoted(lexer, from, next);
        else emit(lexer, c_ast_keyword(word) ? C_AST_KEYWORD : C_AST_IDENT, from, false);
        return;
    }
    if (digit(c) || (c == '.' && from + 1 < text.len && digit((unsigned char)text.ptr[from + 1]))) {
        scan_number(lexer, from);
        return;
    }
    if (c == '"' || c == '\'') {
        scan_quoted(lexer, from, (char)c);
        return;
    }
    const size_t punct = c_ast_punctuator_length(sv_tail(text, from));
    if (punct) {
        lexer->cursor += punct;
        emit(lexer, C_AST_PUNCT, from, false);
        return;
    }
    lexer->cursor++;
    char message[] = "Stray `?` in program";
    message[7] = (char)c;
    error(lexer, from, "stray-character", sv_make(message, sizeof message - 1));
}

void c_ast_lex(const CAstSource *source, const CAstLexCallbacks *callbacks) {
    Lexer lexer = {.source = source, .text = str_view(&source->text), .callbacks = callbacks, .directive = -1};
    bool at_line_start = true;
    while (lexer.cursor < lexer.text.len) {
        const size_t from = lexer.cursor;
        const char c = lexer.text.ptr[from];
        if (c == '\n') {
            lexer.cursor++;
            at_line_start = true;
            if (lexer.cursor > lexer.directive_end) lexer.directive = -1;
            continue;
        }
        if (space(c)) {
            lexer.cursor++;
            continue;
        }
        const char next = from + 1 < lexer.text.len ? lexer.text.ptr[from + 1] : 0;
        if (c == '/' && (next == '*' || next == '/')) {
            scan_comment(&lexer, at_line_start);
        } else if (c == '#' && at_line_start && lexer.directive < 0) {
            if (callbacks->directive) {
                const size_t end = sv_find_char(lexer.text, '\n', from);
                lexer.directive_end = end == SV_NPOS ? lexer.text.len : end;
                lexer.directive = callbacks->directive(callbacks->context, span(&lexer, from, lexer.directive_end),
                                                        sv_sub(lexer.text, from, lexer.directive_end - from));
            }
            lexer.cursor++;
            emit(&lexer, C_AST_HASH, from, false);
        } else {
            scan_token(&lexer);
        }
        at_line_start = false;
    }
    emit(&lexer, C_AST_END, lexer.cursor, false);
}
