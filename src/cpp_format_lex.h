#ifndef MEP_CPP_FORMAT_LEX_H
#define MEP_CPP_FORMAT_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CppFmtTokenKind {
    CPP_FMT_IDENT, CPP_FMT_KEYWORD, CPP_FMT_NUMBER, CPP_FMT_STRING, CPP_FMT_CHAR,
    CPP_FMT_HEADER_NAME, CPP_FMT_PUNCT, CPP_FMT_LINE_COMMENT, CPP_FMT_BLOCK_COMMENT,
} CppFmtTokenKind;

// Bound the layout splitters that recurse into nested brackets.
enum { CPP_FMT_MAX_NEST = 400 };

typedef struct CppFmtLexToken {
    CppFmtTokenKind kind;
    StrView text;
    size_t off;
    int line, col, end_line, newlines_before;
    bool pp, pp_lead, starts_line, continuation_after;
} CppFmtLexToken;

typedef ARRAY(CppFmtLexToken) CppFmtLexTokens;

typedef struct CppFmtLexResult {
    bool ok;
    CppFmtLexTokens tokens;
    const char *error;
    int error_line;
} CppFmtLexResult;

/** @brief Returns tokens borrowing their text from source, including any tokens before an error. */
CppFmtLexResult cpp_fmt_lex(StrView source);
/** @brief Checks token spelling, comment text, and preprocessor membership. Sets reason and line on failure. */
bool cpp_fmt_verify_tokens(const CppFmtLexTokens *before, const CppFmtLexTokens *after, Str *reason, int *line);
bool cpp_fmt_ident_cont(char c);
bool cpp_fmt_digit(char c);
bool cpp_fmt_type_keyword(StrView text);
bool cpp_fmt_function_like_keyword(StrView text);
bool cpp_fmt_control_keyword(StrView text);

#ifdef __cplusplus
}
#endif
#endif
