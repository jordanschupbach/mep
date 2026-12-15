#pragma once

// mep's own APL formatter (GNU APL and Dyalog APL): the builtin behind `gf`
// in an APL buffer (mep.format_apl), and textDocument/formatting in
// mep-apl-lsp. Conservative -- it only changes whitespace:
//
//   * the bodies of Dyalog control structures (:If ... :EndIf, :For, :While,
//     :Repeat, :Select, :Trap, :With, :Hold, :Section, :Property) and of
//     :Namespace / :Class scripts are indented `indent` columns past their
//     opening line, and their :Else / :Case / :End lines line up with it;
//   * a dfn whose braces span lines has its body indented `indent` columns
//     past the line holding its `{`, and a line starting with its `}` lines
//     up with that line;
//   * a tradfn's body lines up two columns past its ∇ (the header's text,
//     `∇ R←F Y`), and the closing ∇ with the opening one;
//   * no spaces around ← (`x←1`, `x+←1`), one space on each side of ⋄
//     (`a ⋄ b`), one space between code and a trailing ⍝ comment, and one
//     space after ⍝ when a comment's text starts right after it (`⍝text` ->
//     `⍝ text`; extra spaces after ⍝ are kept: they may be indented code in
//     the documentation);
//   * trailing whitespace is removed.
//
// Lines outside any of these structures keep their indentation, as do lines
// continuing a multi-line ( ) or [ ] (Dyalog array notation), )commands and
// ]user commands. The result is lexed again and must have the same tokens
// as the input (comments compared without the spaces after ⍝); otherwise,
// or when a string is unterminated or a structure is unbalanced, nothing is
// changed and an error says why. Formatting formatted text changes nothing.

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct AplFormatOptions {
    int width;  // unused: no line is broken or joined
    int indent; // columns per control-structure or dfn level (default 4)
} AplFormatOptions;

typedef struct AplFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;  // 1-based, or 0 when the error is not tied to a line
} AplFormatResult;

/** @brief Formats source, preserving the original text in the result on failure.
 * The caller frees the result with apl_format_result_free.
 */
AplFormatResult apl_format(StrView src, const AplFormatOptions *options);
void apl_format_result_free(AplFormatResult *result);

#ifdef __cplusplus
}

#endif
