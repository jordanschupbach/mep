#ifndef MEP_BASH_PARSE_GRAMMAR_H
#define MEP_BASH_PARSE_GRAMMAR_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BashGrammarStop {
    const char *const *words;
    size_t word_count;
    bool paren, case_term, brace;
} BashGrammarStop;

typedef enum BashGrammarTerminator {
    BASH_GRAMMAR_END, BASH_GRAMMAR_SEPARATOR, BASH_GRAMMAR_NEWLINE, BASH_GRAMMAR_UNEXPECTED,
} BashGrammarTerminator;

typedef struct BashPipelinePrefix {
    size_t start, after;
    bool timed, negated, present, empty;
} BashPipelinePrefix;

typedef enum BashCommandStart {
    BASH_COMMAND_SIMPLE, BASH_COMMAND_CLOSER, BASH_COMMAND_SUBSHELL, BASH_COMMAND_ARITHMETIC,
    BASH_COMMAND_GROUP, BASH_COMMAND_IF, BASH_COMMAND_WHILE, BASH_COMMAND_UNTIL,
    BASH_COMMAND_FOR, BASH_COMMAND_SELECT, BASH_COMMAND_CASE, BASH_COMMAND_FUNCTION,
    BASH_COMMAND_CONDITIONAL, BASH_COMMAND_COPROC,
} BashCommandStart;

typedef enum BashConditionalToken {
    BASH_COND_WORD, BASH_COND_EOF, BASH_COND_CLOSE_TEST, BASH_COND_OPEN_GROUP, BASH_COND_CLOSE_GROUP,
    BASH_COND_NOT, BASH_COND_AND, BASH_COND_OR, BASH_COND_NEWLINE,
} BashConditionalToken;

typedef enum BashConditionalRhs {
    BASH_COND_LITERAL_RHS, BASH_COND_PATTERN_RHS, BASH_COND_REGEX_RHS,
} BashConditionalRhs;

BashCommandStart bash_grammar_command_start(StrView source, size_t end, size_t pos);
bool bash_grammar_function_body(StrView source, size_t pos);
BashConditionalToken bash_grammar_conditional_token(StrView source, size_t pos);
BashConditionalRhs bash_grammar_conditional_rhs(StrView op);
bool bash_grammar_word_is(StrView source, size_t pos, const char *word);

bool bash_grammar_at_stop(StrView source, size_t pos, const BashGrammarStop *stop);
BashGrammarTerminator bash_grammar_terminator(StrView source, size_t pos, const BashGrammarStop *stop, char *separator);
BashPipelinePrefix bash_grammar_pipeline_prefix(StrView source, size_t pos);
const char *bash_grammar_chain_operator(StrView source, size_t pos, bool pipeline);

#ifdef __cplusplus
}
#endif

#endif
