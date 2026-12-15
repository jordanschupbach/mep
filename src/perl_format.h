#pragma once

// mep's own Perl formatter: the builtin behind `gf` in a .pl/.pm/.t buffer
// (mep.format_perl) and textDocument/formatting in mep-perl-lsp.
//
// Perl's syntax is too context-dependent to re-lex safely by hand, so the
// file is parsed with the vendored tree-sitter-perl grammar, and the
// formatter changes only the whitespace at the start and end of lines:
//   - a statement's first line, and a line that closes a bracket, is
//     re-indented from the bracket structure: one level per enclosing block
//     or bracket opened at the end of a line, `}` / `)` / `]` back at the
//     opening line's indentation;
//   - a line continuing a statement (a long `print ... .` chain, `->method`
//     on its own line, arguments aligned under an open `(`) keeps its
//     position relative to the statement's first line, so hand alignment
//     (perltidy's) survives a re-indent;
//   - trailing whitespace removed, the file ending in one newline;
//   - POD, heredoc bodies and terminators, multi-line strings, regexes and
//     `qw()` lists, formats and everything after __END__/__DATA__ are kept
//     byte for byte.
// The indentation step is read off the file (the examples of one project
// use 2 columns, its generated binding 4) unless Options::indent forces one.
// A file tree-sitter-perl does not parse cleanly is refused (the error's
// line is reported), and the output is parsed again and must hold the same
// tokens as the input; otherwise Format refuses. Formatting its own output
// changes nothing.

#include "base/defaults.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PerlFormatOptions {
    int width MEP_DEFAULT(100);
    int indent MEP_DEFAULT(0);
} PerlFormatOptions;

typedef struct PerlFormatResult {
    bool ok;
    Str text, error;
    int error_line;
} PerlFormatResult;

void perl_format(StrView source, const PerlFormatOptions *options, PerlFormatResult *result);
int perl_detect_indent(StrView source);
void perl_format_result_free(PerlFormatResult *result);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <string_view>

namespace perlfmt {

using Options = PerlFormatOptions;

struct Result {
    bool ok = false;
    std::string text;
    std::string error;
    int error_line = 0;  // 1-based; 0 when not tied to a line
};

/** @brief Formats Perl source; on failure `ok` is false and `text` is the input unchanged. */
Result Format(std::string_view src, const Options &opts = {});

/** @brief The indentation step the file uses (2, 3, 4, 8, ...), 0 when no line is indented. */
int DetectIndent(std::string_view src);

}  // namespace perlfmt

#endif  // __cplusplus
