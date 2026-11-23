// External scanner for tree-sitter-vb (mep's own Visual Basic grammar).
//
// A newline is a token (_newline) only where a statement may end; elsewhere
// it is whitespace (the grammar's extras), which is VB's implicit line
// continuation. A LINQ query continues on the next line when that line
// starts with a query clause keyword (`Where`, `Select`, `Order By`...):
// then the newline is _query_newline instead, decided here by looking past
// it, so the parser never has to guess.

#include "tree_sitter/parser.h"

#include <stdbool.h>
#include <string.h>

enum TokenType { NEWLINE, QUERY_NEWLINE };

void *tree_sitter_vb_external_scanner_create(void) { return NULL; }
void tree_sitter_vb_external_scanner_destroy(void *payload) { (void)payload; }
unsigned tree_sitter_vb_external_scanner_serialize(void *payload, char *buffer) {
    (void)payload;
    (void)buffer;
    return 0;
}
void tree_sitter_vb_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {
    (void)payload;
    (void)buffer;
    (void)length;
}

static bool is_ident_char(int32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

static bool query_keyword(const char *word) {
    static const char *const kKeywords[] = {"where", "select", "order", "group", "join", "let", "take",
                                            "skip", "distinct", "into", "from", "aggregate"};
    for (size_t i = 0; i < sizeof kKeywords / sizeof kKeywords[0]; i++) {
        if (strcmp(word, kKeywords[i]) == 0) return true;
    }
    return false;
}

bool tree_sitter_vb_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    (void)payload;
    if (!valid_symbols[NEWLINE] && !valid_symbols[QUERY_NEWLINE]) return false;
    while (lexer->lookahead == ' ' || lexer->lookahead == '\t' || lexer->lookahead == '\f') {
        lexer->advance(lexer, true);
    }
    if (lexer->lookahead == '\r') lexer->advance(lexer, false);
    if (lexer->lookahead != '\n') return false;
    lexer->advance(lexer, false);
    lexer->mark_end(lexer);
    if (valid_symbols[QUERY_NEWLINE]) {
        while (lexer->lookahead == ' ' || lexer->lookahead == '\t') lexer->advance(lexer, false);
        char word[16];
        size_t n = 0;
        while (is_ident_char(lexer->lookahead) && n < sizeof word - 1) {
            int32_t c = lexer->lookahead;
            word[n++] = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
            lexer->advance(lexer, false);
        }
        word[n] = '\0';
        if (n > 0 && !is_ident_char(lexer->lookahead) && query_keyword(word)) {
            lexer->result_symbol = QUERY_NEWLINE;
            return true;
        }
    }
    if (!valid_symbols[NEWLINE]) return false;
    lexer->result_symbol = NEWLINE;
    return true;
}
