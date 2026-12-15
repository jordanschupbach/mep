#ifndef MEP_VB_FORMAT_H
#define MEP_VB_FORMAT_H

// mep's own Visual Basic (VB.NET) formatter: the builtin behind `gf` in a
// .vb buffer (mep.format_vb) and textDocument/formatting in mep-vb-lsp.
//
// It changes only whitespace and keyword casing, never line breaks:
//   - block structure re-indented (Namespace/Module/Class/Structure/
//     Interface/Enum, Sub/Function/Operator/Property/Get/Set/Custom Event,
//     If/ElseIf/Else, Select Case/Case, For/For Each/Next, While, Do/Loop,
//     Try/Catch/Finally, Using, With, SyncLock, multi-line lambdas);
//     continuation lines (explicit ` _` or implicit) one level per line that
//     opened an unclosed bracket, at least one;
//   - reserved keywords in VB's canonical casing (`end sub` -> `End Sub`),
//     contextual ones only where they are keywords (`Option Strict On`);
//   - one space around binary operators and after commas, none inside
//     brackets, before `(` of a call or after a unary minus.
// Comments, strings (also multi-line and interpolated ones), directives and
// line continuations are kept. The output is lexed again and must hold the
// same tokens as the input (keywords compared ignoring case); otherwise
// Format refuses with an error. Formatting its own output changes nothing.

#include "vb_format_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VbFormatOptions {
#ifdef __cplusplus
    int width = 100, indent = 4;
#else
    int width, indent;
#endif
} VbFormatOptions;

typedef struct VbFormatResult {
    Str text, error;
    int error_line;
    bool ok;
} VbFormatResult;

/* A null options pointer uses defaults. Release results with vb_format_result_free. */
VbFormatResult vb_format_source(StrView source, const VbFormatOptions *options);
void vb_format_result_free(VbFormatResult *result);

#ifdef __cplusplus
}

#include <string>
#include <string_view>
#include <vector>

namespace vbfmt {

using Options = VbFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats VB source; on failure `ok` is false and `text` is the input unchanged. */
Result Format(std::string_view src, const Options &opts = {});

// --- The lexer (shared with mep-vb-lsp) ---------------------------------------------

enum class TokKind {
    Identifier = VB_LEX_IDENTIFIER,  // also escaped [names], names with a type character (Mid$) and keywords after `.`
    Keyword = VB_LEX_KEYWORD,     // a reserved keyword (canonical spelling in `canon`)
    Number = VB_LEX_NUMBER,
    String = VB_LEX_STRING,      // "...", "x"c, $"..." (interpolated), #date#
    Operator = VB_LEX_OPERATOR,    // operators and punctuation
    Comment = VB_LEX_COMMENT,     // ' ... or REM ...
    Continuation = VB_LEX_CONTINUATION,  // ` _` at the end of a line (with any comment after it)
    Directive = VB_LEX_DIRECTIVE,   // a #If / #Region / ... line
    Newline = VB_LEX_NEWLINE,
};

struct Token {
    TokKind kind = TokKind::Operator;
    std::string_view text;
    int line = 0;      // 0-based line of the first character
    int col = 0;       // byte column
    int end_line = 0;  // line of the last character (strings may span lines)
    const char *canon = nullptr;  // keywords: the canonical spelling
};

/** @brief Tokens of `src` (views into it), newlines included; never fails. */
std::vector<Token> Lex(std::string_view src);
/** @brief The canonical spelling of a reserved VB keyword, or nullptr (case-insensitive). */
const char *ReservedKeyword(std::string_view word);
/** @brief The canonical spelling of any VB keyword, reserved or contextual, or nullptr. */
const char *AnyKeyword(std::string_view word);
/** @brief Case-insensitive ASCII comparison. */
bool IEquals(std::string_view a, std::string_view b);

}  // namespace vbfmt

#endif  // __cplusplus
#endif  // MEP_VB_FORMAT_H
