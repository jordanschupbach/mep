#ifndef MEP_BASH_LSP_H
#define MEP_BASH_LSP_H

#include "bash_lsp_index.h"
#include "bash_lsp_vocab.h"

// Query results live until bash_index_free.

// The analysis half of mep's own Bash language server (the wire half is
// bash_lsp_server.c, the `mep-bash-lsp` binary; kBuiltinLsp's `bash_ls`
// registry entry in main.c is what spawns it, and the same binary is a
// command-line linter with `--lint`).
//
// Entirely in-house: no shell is started and nothing is run. Everything
// here is a pure function over the document's lines, read by bash_parse.h
// -- whose syntax errors agree with `bash -n` -- so the whole server is
// testable without a client and without bash installed
// (bash_lsp_test.c drives all of it directly).
//
// Scope, named rather than silently omitted:
//   - One file at a time. A script that `source`s another, or is meant to
//     be sourced, shares variables and functions this server cannot see;
//     the name checks (unused and undefined variables) calibrate themselves
//     to that, below, rather than reporting unconditionally.
//   - Variables are scoped the way a reader thinks of them, not the way
//     bash resolves them at run time (dynamic scoping): a name declared
//     `local` (or with declare/typeset) inside a function belongs to that
//     function; every other name is global.
//   - Aliases are not expanded, and `eval`'d strings are not read.
//   - Formatting is mep's Bash formatter (bash_format.h, shfmt's layout),
//     the one `gf` runs; here-document bodies and the inside of strings are
//     never touched.
//
// Positions are 0-based lines and 0-based byte columns (`positionEncoding:
// "utf-8"`), as everywhere in mep's own servers.

// --- Diagnostics --------------------------------------------------------

typedef enum { BASH_ERROR = 1, BASH_WARNING = 2, BASH_INFORMATION = 3, BASH_HINT = 4 } BashLspSeverity;

typedef struct {
    BashRange range;
    BashLspSeverity severity;
    // Stable machine-readable id ("syntax-error", "unused-variable", ...),
    // the LSP Diagnostic.code and what `--lint` prints. Tests assert on
    // these, never on the message wording.
    StrView code;
    StrView message;
} BashLspDiagnostic;
typedef ARRAY(BashLspDiagnostic) BashDiagnostics;

/**
 * @brief Lints a Bash script: bash's own syntax errors, then the checks listed in help/bash-lsp.org.
 * @param ix indexed script
 * @return every diagnostic, in source order
 */
BashDiagnostics bash_lsp_diagnostics(BashIndex *ix);

/** @brief `path:line:col: severity: message [code]`, 1-based, as `mep-bash-lsp --lint` prints it. */
Str bash_lsp_format_diagnostic(StrView path, const BashLspDiagnostic *d);

/** @brief Whether a diagnostic makes `--lint` exit non-zero (an error or a warning). */
bool bash_lsp_diagnostic_fails(const BashLspDiagnostic *d);

// --- Completion ---------------------------------------------------------

typedef struct {
    StrList dirs, commands;
    int64_t refreshed;
} BashPath;
void bash_path_free(BashPath *path);

typedef enum {
    BASH_KIND_TEXT = 1,
    BASH_KIND_FUNCTION = 3,
    BASH_KIND_VARIABLE = 6,
    BASH_KIND_MODULE = 9,
    BASH_KIND_KEYWORD = 14,
    BASH_KIND_FILE = 17,
    BASH_KIND_CONSTANT = 21,
    BASH_KIND_OPERATOR = 24,
} BashLspKind;

typedef struct {
    StrView label;
    StrView insert_text; // single-line
    BashLspKind kind;
    StrView detail;
    StrView documentation;
    // Byte columns on the request's line: the word being completed (after
    // a `$` or `${`, the name part only).
    int replace_start;
    int replace_end;
} BashLspCompletionItem;
typedef ARRAY(BashLspCompletionItem) BashCompletions;

/**
 * @brief Completions for a cursor position: variables after `$`/`${`, commands in command position (keywords,
 *        builtins, the file's functions, executables on PATH), a builtin's options after `-`, test operators in
 *        `[[ ]]`, and option names after `set -o` and `shopt`.
 * @param ix the script
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param path_dirs cached executable names from PATH, or NULL to skip
 */
BashCompletions bash_lsp_completions(BashIndex *ix, int line, int col, BashPath *path_dirs);

// --- Hover --------------------------------------------------------------

typedef struct {
    bool found;
    StrView text;
    BashRange range;
} BashLspHoverInfo;

/**
 * @brief Explains what is under the cursor: a builtin or keyword, a test operator, a shell variable, a
 *        parameter-expansion operator, or one of the file's functions and variables.
 */
BashLspHoverInfo bash_lsp_hover(BashIndex *ix, int line, int col);

// --- Signature help -----------------------------------------------------

typedef struct {
    bool found;
    StrView label; // "read [-ers] [-a array] ... [name ...]", or "greet name [greeting]"
    StrView documentation;
    BashStrings params; // substrings of `label`
    int active_param;
} BashLspSignature;

/**
 * @brief The synopsis of the command the cursor is in: a builtin's, or a file function's, its positional
 *        parameters named from `local name=$1` and the like; the active one is the argument being typed.
 */
BashLspSignature bash_lsp_signature_help(BashIndex *ix, int line, int col);

// --- Document symbols ---------------------------------------------------

typedef enum {
    BASH_SYMBOL_FUNCTION = 12,
    BASH_SYMBOL_VARIABLE = 13,
    BASH_SYMBOL_CONSTANT = 14, // readonly / declare -r
} BashLspSymbolKind;

typedef struct {
    StrView name;
    StrView detail;
    BashLspSymbolKind kind;
    BashRange range;
    BashRange sel_range;
    int parent;
} BashLspSymbol;
typedef ARRAY(BashLspSymbol) BashSymbols;

/** @brief The outline: functions (nested ones under their parent), and the global variables at top level. */
BashSymbols bash_lsp_symbols(BashIndex *ix);

// --- Folding ------------------------------------------------------------

typedef struct {
    int start_line;
    int end_line;
    StrView kind; // "" or "comment"
} BashLspFold;
typedef ARRAY(BashLspFold) BashFolds;

/** @brief Folds for multi-line compound commands, functions, here-documents, arrays and comment runs. */
BashFolds bash_lsp_folds(BashIndex *ix);

// --- Definition / references / rename -----------------------------------

typedef struct {
    bool found;
    BashRange range;
} BashLspLocation;

/** @brief Where the variable or function under the cursor is defined (its first assignment, in its scope). */
BashLspLocation bash_lsp_definition(BashIndex *ix, int line, int col);

typedef struct {
    BashRange range;
    bool is_write;
    bool is_definition;
} BashLspReference;
typedef ARRAY(BashLspReference) BashReferences;

/** @brief Every occurrence of the variable or function under the cursor, in its scope, in source order. */
BashReferences bash_lsp_references(BashIndex *ix, int line, int col);

typedef struct {
    bool found;
    BashRange range;
    StrView placeholder;
} BashLspRenameTarget;

/** @brief textDocument/prepareRename: the file's own variables and functions; not specials, builtins or env. */
BashLspRenameTarget bash_lsp_prepare_rename(BashIndex *ix, int line, int col);

typedef struct {
    BashRange range;
    StrView new_text;
} BashLspTextEdit;
typedef ARRAY(BashLspTextEdit) BashEdits;

/**
 * @brief The edits renaming the variable or function under the cursor everywhere in its scope.
 * @param error why nothing can be renamed (an invalid new name, a name that is not the file's own)
 */
BashEdits bash_lsp_rename(BashIndex *ix, int line, int col, StrView new_name, Str *error);

// --- Formatting ---------------------------------------------------------

/**
 * @brief Formats the script with mep's Bash formatter (bash_format.h): one edit replacing the changed lines,
 *        none when it is already formatted or cannot be (a syntax error).
 * @param default_indent the indent unit for a script with no indented code to take one from ("" for tabs)
 */
BashEdits bash_lsp_format(BashIndex *ix, StrView default_indent);

#endif
