#include "bash_parse_grammar.h"

#include "bash_parse_lex.h"

#include <string.h>

static size_t normalize(StrView source, size_t pos) {
    return bash_lex_normalize(source.ptr, source.len, pos);
}

static char byte_at(StrView source, size_t pos) {
    return pos < source.len ? source.ptr[pos] : '\0';
}

static size_t advance(StrView source, size_t pos) {
    return pos < source.len ? normalize(source, pos + 1) : pos;
}

static const char *peek_operator(StrView source, size_t pos) {
    const size_t next = advance(source, pos);
    const size_t third = advance(source, next);
    return bash_lex_operator(byte_at(source, pos), byte_at(source, next), byte_at(source, third));
}

static size_t skip_blanks(StrView source, size_t pos) {
    while (bash_lex_is_blank(byte_at(source, pos))) pos = advance(source, pos);
    return pos;
}

static bool plain_matches(StrView source, size_t pos, size_t length, const char *word) {
    if (strlen(word) != length) return false;
    for (size_t i = 0; i < length; ++i) {
        if (source.ptr[pos] != word[i]) return false;
        pos = advance(source, pos);
    }
    return true;
}

bool bash_grammar_at_stop(StrView source, size_t pos, const BashGrammarStop *stop) {
    pos = normalize(source, pos);
    const char ch = byte_at(source, pos);
    if ((stop->paren && ch == ')') || (stop->brace && ch == '}')) return true;
    if (stop->case_term) {
        const char *op = peek_operator(source, pos);
        if (strcmp(op, ";;") == 0 || strcmp(op, ";&") == 0 || strcmp(op, ";;&") == 0) return true;
    }
    if (!stop->word_count) return false;
    size_t length;
    if (bash_lex_plain_word_end(source, pos, &length) == SV_NPOS) return false;
    for (size_t i = 0; i < stop->word_count; ++i) {
        if (plain_matches(source, pos, length, stop->words[i])) return true;
    }
    return false;
}

BashGrammarTerminator bash_grammar_terminator(StrView source, size_t pos, const BashGrammarStop *stop, char *separator) {
    pos = normalize(source, pos);
    const char *op = peek_operator(source, pos);
    if (strcmp(op, ";") == 0 || strcmp(op, "&") == 0) {
        *separator = op[0];
        return BASH_GRAMMAR_SEPARATOR;
    }
    if (strcmp(op, "\n") == 0) return BASH_GRAMMAR_NEWLINE;
    if (pos >= source.len || bash_grammar_at_stop(source, pos, stop)) return BASH_GRAMMAR_END;
    return BASH_GRAMMAR_UNEXPECTED;
}

BashPipelinePrefix bash_grammar_pipeline_prefix(StrView source, size_t pos) {
    pos = skip_blanks(source, normalize(source, pos));
    BashPipelinePrefix prefix = {.start = pos, .after = pos};
    for (;;) {
        size_t length;
        size_t end = bash_lex_plain_word_end(source, pos, &length);
        if (end == SV_NPOS) break;
        if (plain_matches(source, pos, length, "time")) {
            prefix.timed = true;
            pos = skip_blanks(source, normalize(source, end));
            for (;;) {
                end = bash_lex_plain_word_end(source, pos, &length);
                if (end == SV_NPOS || (!plain_matches(source, pos, length, "-p") &&
                                       !plain_matches(source, pos, length, "--"))) break;
                pos = skip_blanks(source, normalize(source, end));
            }
        } else if (plain_matches(source, pos, length, "!")) {
            prefix.negated = !prefix.negated;
            pos = skip_blanks(source, normalize(source, end));
        } else {
            break;
        }
        prefix.present = true;
        prefix.after = pos;
    }
    if (prefix.present) {
        const char *op = peek_operator(source, pos);
        prefix.empty = pos >= source.len || strcmp(op, ";") == 0 || strcmp(op, "\n") == 0 ||
                       strcmp(op, "&") == 0 || strcmp(op, ")") == 0 || strcmp(op, "&&") == 0 ||
                       strcmp(op, "||") == 0;
    }
    return prefix;
}

const char *bash_grammar_chain_operator(StrView source, size_t pos, bool pipeline) {
    const char *op = peek_operator(source, normalize(source, pos));
    if (pipeline) return strcmp(op, "|") == 0 || strcmp(op, "|&") == 0 ? op : NULL;
    return strcmp(op, "&&") == 0 || strcmp(op, "||") == 0 ? op : NULL;
}

bool bash_grammar_word_is(StrView source, size_t pos, const char *word) {
    pos = normalize(source, pos);
    size_t length;
    return bash_lex_plain_word_end(source, pos, &length) != SV_NPOS && plain_matches(source, pos, length, word);
}

static BashCommandStart keyword_command(StrView source, size_t pos) {
    static const struct {
        const char *word;
        BashCommandStart command;
    } keywords[] = {
        {"{", BASH_COMMAND_GROUP}, {"if", BASH_COMMAND_IF},
        {"while", BASH_COMMAND_WHILE}, {"until", BASH_COMMAND_UNTIL},
        {"for", BASH_COMMAND_FOR}, {"select", BASH_COMMAND_SELECT},
        {"case", BASH_COMMAND_CASE}, {"function", BASH_COMMAND_FUNCTION},
        {"[[", BASH_COMMAND_CONDITIONAL}, {"coproc", BASH_COMMAND_COPROC},
    };
    size_t length;
    if (bash_lex_plain_word_end(source, pos, &length) == SV_NPOS) return BASH_COMMAND_SIMPLE;
    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); ++i) {
        if (plain_matches(source, pos, length, keywords[i].word)) return keywords[i].command;
    }
    // All closing keywords fit. Use the normal lexer vocabulary after removing continuations.
    char word[4];
    if (length <= sizeof(word)) {
        bash_lex_copy_plain_word(source, pos, length, word);
        if (bash_lex_is_closer(sv_make(word, length))) return BASH_COMMAND_CLOSER;
    }
    return BASH_COMMAND_SIMPLE;
}

BashCommandStart bash_grammar_command_start(StrView source, size_t end, size_t pos) {
    const StrView window = sv_make(source.ptr, end);
    pos = normalize(window, pos);
    if (byte_at(window, pos) == '(') {
        const size_t next = advance(window, pos);
        if (byte_at(window, next) == '(' && bash_lex_looks_like_arith(source, end, pos, 2)) {
            return BASH_COMMAND_ARITHMETIC;
        }
        return BASH_COMMAND_SUBSHELL;
    }
    return keyword_command(window, pos);
}

bool bash_grammar_function_body(StrView source, size_t pos) {
    pos = normalize(source, pos);
    if (byte_at(source, pos) == '(') return true;
    switch (keyword_command(source, pos)) {
        case BASH_COMMAND_GROUP:
        case BASH_COMMAND_IF:
        case BASH_COMMAND_WHILE:
        case BASH_COMMAND_UNTIL:
        case BASH_COMMAND_FOR:
        case BASH_COMMAND_SELECT:
        case BASH_COMMAND_CASE:
        case BASH_COMMAND_CONDITIONAL:
            return true;
        default:
            return false;
    }
}

BashConditionalToken bash_grammar_conditional_token(StrView source, size_t pos) {
    pos = normalize(source, pos);
    if (pos >= source.len) return BASH_COND_EOF;
    const char first = byte_at(source, pos);
    const size_t after = advance(source, pos);
    const char second = byte_at(source, after);
    if (first == ']' && second == ']' && bash_lex_is_meta(byte_at(source, advance(source, after)))) {
        return BASH_COND_CLOSE_TEST;
    }
    if (first == '(') return BASH_COND_OPEN_GROUP;
    if (first == ')') return BASH_COND_CLOSE_GROUP;
    if (first == '!' && bash_lex_is_meta(second)) return BASH_COND_NOT;
    if (first == '&' && second == '&') return BASH_COND_AND;
    if (first == '|' && second == '|') return BASH_COND_OR;
    if (first == '\n') return BASH_COND_NEWLINE;
    return BASH_COND_WORD;
}

BashConditionalRhs bash_grammar_conditional_rhs(StrView op) {
    if (sv_eq_cstr(op, "=~")) return BASH_COND_REGEX_RHS;
    if (sv_eq_cstr(op, "=") || sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=")) return BASH_COND_PATTERN_RHS;
    return BASH_COND_LITERAL_RHS;
}
