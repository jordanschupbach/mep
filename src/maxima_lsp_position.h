#ifndef MEP_MAXIMA_LSP_POSITION_H
#define MEP_MAXIMA_LSP_POSITION_H

#include "maxima_lex.h"
#include "maxima_lsp_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MxLspWord {
    StrView text;
    int start, end;
} MxLspWord;

// Returns an empty view when there is no name at or immediately before the cursor.
MxLspWord mx_lsp_name_at(StrView line, int col);

// Returns the first documented symbolic operator covering the cursor.
const MaximaLspVocabEntry *mx_lsp_operator_at(StrView line, int col, int *start, int *end);

typedef struct MxLspCall {
    StrView name;
    int arg;
} MxLspCall;

// Finds the innermost call still open before the cursor. Its name borrows from tokens.
MxLspCall mx_lsp_call_at(const MxLexToken *tokens, size_t count, int line, int col);

typedef struct MxLspParseFlags {
    bool has_packages, kills_definitions;
} MxLspParseFlags;

MxLspParseFlags mx_lsp_parse_flags(const MxLexToken *tokens, size_t count);
const MxLexToken *mx_lsp_load_argument(const MxLexToken *tokens, size_t count);
const MxLexToken *mx_lsp_load_argument_at(const MxLexToken *tokens, size_t count, int line, int col);
// Returns an owned path if the file exists. An empty directory disables the lookup.
Str mx_lsp_existing_load_path(StrView directory, StrView target);

#ifdef __cplusplus
}
#endif
#endif
