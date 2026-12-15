#include "cpp_ast_lex.h"

#include "base/sort.h"

bool cpp_lex_pos_less(CppLexPos a, CppLexPos b) {
    return a.line != b.line ? a.line < b.line : a.col < b.col;
}

bool cpp_lex_ident_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$' || c >= 0x80;
}

bool cpp_lex_ident_char(unsigned char c) {
    return cpp_lex_ident_start(c) || (c >= '0' && c <= '9');
}

static int compare_word(const void *entry, const void *key, void *ctx) {
    (void)ctx;
    return sv_cmp(sv_from_cstr(*(const char *const *)entry), *(const StrView *)key);
}

static bool word_in(const char *const *words, size_t count, StrView word) {
    const size_t i = sort_lower_bound(words, count, sizeof(*words), &word, compare_word, NULL);
    return i < count && sv_eq_cstr(word, words[i]);
}

// C++20 reserved words and compiler extensions. Contextual identifiers are kept out.
bool cpp_lex_keyword(StrView word) {
    static const char *const words[] = {
        "__alignof__", "__asm", "__asm__", "__attribute", "__attribute__", "__builtin_va_arg", "__cdecl",
        "__const", "__declspec", "__decltype", "__extension__", "__forceinline", "__imag__", "__inline",
        "__inline__", "__int64", "__label__", "__real__", "__restrict", "__restrict__", "__signed__",
        "__stdcall", "__typeof", "__typeof__", "__volatile__", "alignas", "alignof", "and",
        "and_eq", "asm", "auto", "bitand", "bitor", "bool", "break",
        "case", "catch", "char", "char16_t", "char32_t", "char8_t", "class",
        "co_await", "co_return", "co_yield", "compl", "concept", "const", "const_cast",
        "consteval", "constexpr", "constinit", "continue", "decltype", "default", "delete",
        "do", "double", "dynamic_cast", "else", "enum", "explicit", "export",
        "extern", "false", "float", "for", "friend", "goto", "if",
        "inline", "int", "long", "mutable", "namespace", "new", "noexcept",
        "not", "not_eq", "nullptr", "operator", "or", "or_eq", "private",
        "protected", "public", "register", "reinterpret_cast", "requires", "return", "short",
        "signed", "sizeof", "static", "static_assert", "static_cast", "struct", "switch",
        "template", "this", "thread_local", "throw", "true", "try", "typedef",
        "typeid", "typename", "union", "unsigned", "using", "virtual", "void",
        "volatile", "wchar_t", "while", "xor", "xor_eq",
    };
    return word_in(words, sizeof(words) / sizeof(*words), word);
}

bool cpp_lex_fundamental_type(StrView word) {
    static const char *const words[] = {
        "__int64", "auto", "bool", "char", "char16_t", "char32_t", "char8_t",
        "double", "float", "int", "long", "short", "signed", "unsigned",
        "void", "wchar_t",
    };
    return word_in(words, sizeof(words) / sizeof(*words), word);
}

static const char *alternative(StrView word) {
    static const struct { const char *word, *op; } table[] = {
        {"and", "&&"}, {"and_eq", "&="}, {"bitand", "&"}, {"bitor", "|"}, {"compl", "~"},
        {"not", "!"}, {"not_eq", "!="}, {"or", "||"}, {"or_eq", "|="}, {"xor", "^"}, {"xor_eq", "^="},
    };
    for (size_t i = 0; i < sizeof(table) / sizeof(*table); i++) {
        if (sv_eq_cstr(word, table[i].word)) return table[i].op;
    }
    return NULL;
}

// Longest match first.
static const char *const punctuators[] = {
    "<<=", ">>=", "->*", "...", "<=>", "##", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||",
    "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "->", ".*", "::", "#",
    "+", "-", "*", "/", "%", "^", "&", "|", "~", "!", "=", "<", ">", ",",
    ".", "?", ":", ";", "(", ")", "[", "]", "{", "}",
};

typedef struct Lexer {
    CppLexResult out;
    ARRAY(CppLexPos) positions;
    CppLexPos end;
    StrView source;
    size_t cursor;
    bool bol, space_before, collect_errors, collect_comments;
    int directive_line;
} Lexer;

static void splice_lines(Lexer *lexer, const StrView *lines, size_t count) {
    size_t total = 0;
    for (size_t i = 0; i < count; i++) total += lines[i].len + 1;
    str_reserve(&lexer->out.source, total);
    array_reserve(&lexer->positions, total);
    for (size_t i = 0; i < count; i++) {
        StrView line = lines[i];
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        const bool splice = line.len && i + 1 < count && line.ptr[line.len - 1] == '\\';
        if (splice) line.len--;
        str_append(&lexer->out.source, line);
        for (size_t j = 0; j < line.len; j++) {
            array_push(&lexer->positions, ((CppLexPos){(int)i, (int)j}));
        }
        if (!splice) {
            str_push(&lexer->out.source, '\n');
            array_push(&lexer->positions, ((CppLexPos){(int)i, (int)line.len}));
        }
    }
    if (count) lexer->end = (CppLexPos){(int)(count - 1), (int)lines[count - 1].len};
    lexer->source = str_view(&lexer->out.source);
}

static CppLexPos position(const Lexer *lexer, size_t i) {
    return i < lexer->positions.len ? lexer->positions.items[i] : lexer->end;
}

static bool space(char c) { return c == ' ' || c == '\t' || c == '\v' || c == '\f' || c == '\r'; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

static void diagnostic(Lexer *lexer, CppLexPos start, CppLexPos end, const char *code, const char *message) {
    if (!lexer->collect_errors) return;
    array_push(&lexer->out.errors, ((CppLexError){start, end, code, str_from_cstr(message)}));
}

static void comment(Lexer *lexer, bool block) {
    const StrView source = lexer->source;
    const size_t start = lexer->cursor;
    size_t i = start + 2;
    bool closed = !block;
    if (!block) {
        while (i < source.len && source.ptr[i] != '\n') i++;
    } else {
        while (i + 1 < source.len) {
            if (source.ptr[i] == '*' && source.ptr[i + 1] == '/') {
                i += 2;
                closed = true;
                break;
            }
            i++;
        }
        if (!closed) i = source.len;
    }
    if (lexer->collect_comments) {
        CppLexPos end = position(lexer, i - 1);
        end.col++;
        const StrView text = sv_sub(source, start, i - start);
        const bool doc = block ? sv_starts_with(text, SV_LIT("/**")) || sv_starts_with(text, SV_LIT("/*!"))
                               : sv_starts_with(text, SV_LIT("///")) || sv_starts_with(text, SV_LIT("//!"));
        array_push(&lexer->out.comments, ((CppLexComment){position(lexer, start), end, text, lexer->bol, block, doc}));
    }
    if (!closed) diagnostic(lexer, position(lexer, start), position(lexer, i),
                            "unterminated-comment", "Block comment is never closed");
    if (block) lexer->bol = false;
    lexer->cursor = i;
    lexer->space_before = true;
}

static bool raw_prefix(StrView word) {
    return sv_eq_cstr(word, "R") || sv_eq_cstr(word, "LR") || sv_eq_cstr(word, "uR") ||
           sv_eq_cstr(word, "UR") || sv_eq_cstr(word, "u8R");
}

static bool ordinary_prefix(StrView word) {
    return sv_eq_cstr(word, "L") || sv_eq_cstr(word, "u") || sv_eq_cstr(word, "U") || sv_eq_cstr(word, "u8");
}

static size_t ident_end(StrView source, size_t i) {
    while (i < source.len && cpp_lex_ident_char((unsigned char)source.ptr[i])) i++;
    return i;
}

static size_t raw_literal(StrView source, size_t quote, bool *closed) {
    size_t start = quote + 1, i = start;
    while (i < source.len && source.ptr[i] != '(' && source.ptr[i] != '\n' && i - start < 16) i++;
    if (i < source.len && source.ptr[i] == '(') {
        char closer[18];
        size_t len = 0;
        closer[len++] = ')';
        for (size_t j = start; j < i; j++) closer[len++] = source.ptr[j];
        closer[len++] = '"';
        const size_t end = sv_find(source, sv_make(closer, len), i + 1);
        if (end != SV_NPOS) {
            i = end + len;
            *closed = true;
        } else {
            i = source.len;
        }
    }
    return ident_end(source, i);
}

static size_t ordinary_literal(StrView source, size_t i, bool *closed) {
    const char quote = source.ptr[i++];
    while (i < source.len && source.ptr[i] != '\n') {
        const char c = source.ptr[i++];
        if (c == '\\' && i < source.len && source.ptr[i] != '\n') {
            i++;
        } else if (c == quote) {
            *closed = true;
            return ident_end(source, i);
        }
    }
    return i;
}

static size_t number_end(StrView source, size_t i) {
    if (source.ptr[i] == '.') i++;
    while (i < source.len) {
        const char c = source.ptr[i];
        if (cpp_lex_ident_char((unsigned char)c) || c == '.') {
            const bool exponent = (c == 'e' || c == 'E' || c == 'p' || c == 'P') && i + 1 < source.len &&
                                  (source.ptr[i + 1] == '+' || source.ptr[i + 1] == '-');
            i += exponent ? 2 : 1;
        } else if (c == '\'' && i + 1 < source.len && cpp_lex_ident_char((unsigned char)source.ptr[i + 1])) {
            i += 2;
        } else {
            break;
        }
    }
    return i;
}

static void push_token(Lexer *lexer, CppLexToken token, size_t end) {
    token.end = position(lexer, end);
    array_push(&lexer->out.tokens, token);
    lexer->cursor = end;
    lexer->bol = lexer->space_before = false;
}

static void scan_token(Lexer *lexer) {
    const StrView source = lexer->source;
    const size_t start = lexer->cursor;
    size_t i = start;
    bool raw = false;
    CppLexToken token = {.start = position(lexer, start), .bol = lexer->bol, .space_before = lexer->space_before,
                         .directive_line = lexer->directive_line};
    if (cpp_lex_ident_start((unsigned char)source.ptr[i])) {
        const size_t end = ident_end(source, i);
        const StrView word = sv_sub(source, i, end - i);
        const bool is_raw = raw_prefix(word);
        if (end < source.len && (source.ptr[end] == '"' || source.ptr[end] == '\'') &&
            (is_raw || ordinary_prefix(word))) {
            i = end;
            raw = is_raw && source.ptr[i] == '"';
        } else {
            const bool keyword = cpp_lex_keyword(word);
            const char *op = keyword ? alternative(word) : NULL;
            token.kind = op ? CPP_LEX_OP : keyword ? CPP_LEX_KEYWORD : CPP_LEX_IDENT;
            token.text = op ? sv_from_cstr(op) : word;
            push_token(lexer, token, end);
            return;
        }
    }
    const char c = source.ptr[i];
    if (c == '"' || c == '\'') {
        bool closed = false;
        const size_t end = raw ? raw_literal(source, i, &closed) : ordinary_literal(source, i, &closed);
        token.kind = c == '"' ? CPP_LEX_STRING : CPP_LEX_CHAR;
        token.text = sv_sub(source, start, end - start);
        token.unterminated = !closed;
        if (!closed) {
            const char *code = raw ? "unterminated-raw-string" : c == '"' ? "unterminated-string" : "unterminated-char";
            const char *message = raw ? "Raw string literal is never closed" :
                                  c == '"' ? "String literal is never closed" : "Character literal is never closed";
            diagnostic(lexer, token.start, position(lexer, end), code, message);
        }
        push_token(lexer, token, end);
        return;
    }
    if (digit(c) || (c == '.' && i + 1 < source.len && digit(source.ptr[i + 1]))) {
        const size_t end = number_end(source, i);
        token.kind = CPP_LEX_NUMBER;
        token.text = sv_sub(source, start, end - start);
        push_token(lexer, token, end);
        return;
    }
    for (size_t j = 0; j < sizeof(punctuators) / sizeof(*punctuators); j++) {
        const StrView op = sv_from_cstr(punctuators[j]);
        if (!sv_starts_with(sv_tail(source, i), op)) continue;
        token.kind = CPP_LEX_OP;
        token.text = op;
        if (token.bol && sv_eq_cstr(op, "#")) lexer->directive_line = token.start.line;
        token.directive_line = lexer->directive_line;
        push_token(lexer, token, i + op.len);
        return;
    }

    // Skip a stray byte so the rest of the file can still be analyzed.
    i++;
    if (lexer->collect_errors) {
        Str message = str_from_cstr("Stray '");
        str_push(&message, c);
        str_append_cstr(&message, "' in source: C++ has no token that starts with it");
        array_push(&lexer->out.errors, ((CppLexError){token.start, position(lexer, i), "stray-character", message}));
    }
    lexer->cursor = i;
    lexer->bol = lexer->space_before = false;
}

CppLexResult cpp_lex(const StrView *lines, size_t count, bool collect_errors, bool collect_comments) {
    Lexer lexer = {.bol = true, .directive_line = -1,
                   .collect_errors = collect_errors, .collect_comments = collect_comments};
    splice_lines(&lexer, lines, count);
    array_reserve(&lexer.out.tokens, lexer.source.len / 4 + 8);
    while (lexer.cursor < lexer.source.len) {
        const char c = lexer.source.ptr[lexer.cursor];
        if (c == '\n') {
            lexer.cursor++;
            lexer.bol = lexer.space_before = true;
            lexer.directive_line = -1;
        } else if (space(c)) {
            lexer.cursor++;
            lexer.space_before = true;
        } else if (c == '/' && lexer.cursor + 1 < lexer.source.len &&
                   (lexer.source.ptr[lexer.cursor + 1] == '/' || lexer.source.ptr[lexer.cursor + 1] == '*')) {
            comment(&lexer, lexer.source.ptr[lexer.cursor + 1] == '*');
        } else {
            scan_token(&lexer);
        }
    }
    const CppLexPos end = position(&lexer, lexer.source.len);
    array_push(&lexer.out.tokens, ((CppLexToken){.kind = CPP_LEX_END, .start = end, .end = end,
                                                .bol = true, .directive_line = -1}));
    array_free(&lexer.positions);
    return lexer.out;
}

void cpp_lex_free(CppLexResult *result) {
    for (size_t i = 0; i < result->errors.len; i++) str_free(&result->errors.items[i].message);
    array_free(&result->errors);
    array_free(&result->comments);
    array_free(&result->tokens);
    str_free(&result->source);
}
