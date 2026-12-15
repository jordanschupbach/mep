#ifndef MEP_PYTHON_LSP_H
#define MEP_PYTHON_LSP_H

#include "python_ast_native.h"
#include "python_lsp_analysis.h"
#include "python_lsp_completion.h"
#include "python_lsp_definition.h"
#include "python_lsp_diagnostics.h"
#include "python_lsp_folds.h"
#include "python_lsp_hover.h"
#include "python_lsp_import.h"
#include "python_lsp_refs.h"
#include "python_lsp_semantic.h"
#include "python_lsp_signature.h"
#include "python_lsp_symbols.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    PythonLspSource source;
    PythonParseResult parse;
    PythonLspAnalysis analysis;
} PythonLspDocument;

// Source lines must outlive the document. The document owns its parse and analysis.
void python_lsp_document_init(PythonLspDocument *document, PythonLspSource source);
void python_lsp_document_free(PythonLspDocument *document);

#ifdef __cplusplus
}  // extern "C"
#endif

#ifdef __cplusplus
// --- C++ shim
#include <span>
#include <string_view>

#include "base/cxx_shim.h"
#include "python_lsp_vocab.h"

#include <functional>
#include <string>
#include <vector>

// The analysis half of mep's own Python language server (the wire half is
// python_lsp_server.cpp, the `mep-python-lsp` binary; kBuiltinLsp's
// `python_ls` registry entry in main.cpp is what spawns it). The syntax
// tree everything here answers from is python_ast.h's.
//
// Deliberately raylib-free and I/O-light, for the same reason org_lsp.h
// is: everything is a pure function over plain std::string lines, so it
// is testable without a GL context, without a language-server client, and
// without a process (python_lsp_test.cpp drives all of it directly). The
// one exception is the filesystem lookup behind PythonLspOptions::
// check_files -- resolving `import sibling` to `sibling.py` next to the
// document, and listing a directory for import completions -- which is
// why that is a flag rather than unconditional.
//
// Scope, named rather than silently omitted (the same convention
// org_lsp.h uses):
//   - One file is the whole world. Nothing here reads another module's
//     source, so an imported name is known to exist and nothing more:
//     `os.pathh` is reported only because os is in this server's own
//     curated stdlib table, never because anything was imported and
//     introspected. That table (PythonLspModuleMembers) covers the
//     standard library's most-used modules and is data, not discovery.
//   - No type inference worth the name. A variable's type is tracked
//     only when it is obvious from the assignment itself -- a literal, a
//     call to a class defined in this file, or a call to a known builtin
//     constructor -- and only to drive attribute completion and hover.
//     Hover/completion can additionally follow assignments, fixed tuple
//     unpacking, known library contracts and optional external return
//     metadata. Unknown or ambiguous results remain unknown.
//   - Diagnostics are the ones a reader could confirm from the file
//     alone: syntax errors, scope errors ("this name is never defined in
//     any enclosing scope"), binding hygiene (unused import, unused
//     local, redefinition), and a small set of idiom checks (mutable
//     default argument, `is` against a literal, bare `except:`). There is
//     no type checking, and there never will be one here: a checker that
//     cannot see the imported modules would be wrong far more often than
//     it was right.
//   - `from x import *` switches the undefined-name check off for the
//     whole file rather than guessing what the star brought in. Same for
//     a module that calls `globals().update(...)` or defines `__getattr__`
//     at module level.
//
// Positions are 0-based lines and 0-based *byte* columns, not UTF-16 code
// units -- see python_ast.h, and org_lsp.h for why mep's client wants it
// that way.

// --- Options ----------------------------------------------------------

// One attribute of an object outside the built-in tables, as some outside
// source (python_lsp_server.cpp asks a real interpreter) describes it.
struct PythonLspExternalMember {
    std::string name;
    int kind = 0;        // a PythonLspKind value (declared below), as an int
    std::string detail;  // signature or type, may be empty
    std::string doc;     // one-line summary, may be empty
};

// A class's importable path, or the fixed elements of a tuple return.
// Empty fields mean unknown; no callable needs to be executed to obtain this.
struct PythonLspExternalType {
    std::string qualified_name;
    std::vector<PythonLspExternalType> elements;
};

struct PythonLspOptions {
    // Directory the document lives in. `import sibling` and
    // `from .mod import x` resolve against it; empty disables both
    // regardless of `check_files`.
    std::string doc_dir;
    // The document's own base name ("server.py"). `__init__.py` gets one
    // special rule: its imports are re-exports, so they are never
    // reported as unused.
    std::string file_name;
    // Whether to touch the filesystem at all (resolving an import to a
    // file, listing a directory for import completions). Off in tests,
    // and off for an unsaved buffer with no directory to resolve against.
    bool check_files = true;
    // Columns past which a line earns a Hint, or 0 for no length check.
    // Not a style opinion this server holds on its own -- it is off
    // unless a caller asks for it.
    int max_line_length = 0;
    // Attribute completion after `np.` / `plt.` / `np.random.`, where the
    // receiver traces back to an import the built-in tables do not cover:
    // called with that dotted path ("numpy.random"), it returns the
    // object's members, or nullptr when it cannot say. Unset (tests, or a
    // caller with no interpreter) keeps the "names this file already uses
    // on that receiver" fallback.
    std::function<const std::vector<PythonLspExternalMember> *(const std::string &qualified)> external_members;
    // Module-name completion beyond the stdlib table and the document's
    // own directory: `import <here>` asks with "" for every importable
    // top-level module, `import numpy.<here>` / `from numpy.<here>` with
    // "numpy" for that package's submodules. nullptr when it cannot say.
    std::function<const std::vector<PythonLspExternalMember> *(const std::string &package)> external_modules;
    // Return metadata for an imported callable (including constructors).
    // Queried lazily for hover/completion receivers, never for diagnostics.
    std::function<PythonLspExternalType(const std::string &qualified)> external_return_type;
};

// --- Diagnostics ------------------------------------------------------

// LSP DiagnosticSeverity, spelled out so callers don't have to remember
// which end of the scale is which.
enum class PythonLspSeverity { Error = 1, Warning = 2, Information = 3, Hint = 4 };

struct PythonLspDiagnostic {
    int line = 0;       // 0-based
    int col_start = 0;  // 0-based byte column, half-open [col_start, col_end)
    int col_end = 0;
    PythonLspSeverity severity = PythonLspSeverity::Error;
    // Stable machine-readable id ("undefined-name", "unused-import", ...),
    // emitted as the LSP Diagnostic.code. Tests assert on these rather
    // than on message wording, so message text stays free to improve.
    std::string code;
    std::string message;
};

/**
 * @brief Analyzes a Python document, reporting syntax, scope and idiom problems.
 * @param lines the document's text, one entry per line (no trailing newlines)
 * @param opts filesystem-resolution and style options (see PythonLspOptions)
 * @return every diagnostic found, in ascending (line, col_start) order
 */
std::vector<PythonLspDiagnostic> PythonLspDiagnostics(const std::vector<std::string> &lines,
                                                      const PythonLspOptions &opts);

// --- Completion -------------------------------------------------------

// LSP CompletionItemKind, only the handful this server actually emits.
enum class PythonLspKind {
    Text = 1,
    Method = 2,
    Function = 3,
    Constructor = 4,
    Field = 5,
    Variable = 6,
    Class = 7,
    Module = 9,
    Property = 10,
    Value = 12,
    Keyword = 14,
    File = 17,
    Folder = 19,
    Constant = 21,
    TypeParameter = 25,
};

struct PythonLspCompletionItem {
    // What the list shows.
    std::string label;
    // What replacing [replace_start, replace_end) with this produces.
    // Always single-line, for the same reason org_lsp.h gives: mep's
    // Editor::AcceptCompletion splices the text into one Buffer line, so
    // an embedded '\n' would corrupt the line model.
    std::string insert_text;
    PythonLspKind kind = PythonLspKind::Text;
    std::string detail;         // short right-hand annotation (a signature, a type)
    std::string documentation;  // longer plain-text explanation
    // Byte columns on the request's own line, aligned to the identifier
    // immediately before the cursor (mep's client replaces exactly that
    // word -- see Editor::UpdateCompletionPopup).
    int replace_start = 0;
    int replace_end = 0;
};

/**
 * @brief Computes Python-aware completions for a cursor position.
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param opts filesystem-resolution options (directory listing for import completions)
 * @return the candidates for this context, already filtered against the typed prefix; empty inside strings and comments
 */
std::vector<PythonLspCompletionItem> PythonLspCompletions(const std::vector<std::string> &lines, int line, int col,
                                                          const PythonLspOptions &opts);

// --- Hover ------------------------------------------------------------

struct PythonLspHoverInfo {
    bool found = false;
    std::string text;  // plain text, possibly multi-line
    int line = 0;      // range the hover applies to
    int col_start = 0;
    int col_end = 0;
};

/**
 * @brief Explains the name, attribute, keyword or literal under a cursor position.
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @return the explanation and the range it covers, or a default-constructed value with `found == false`
 */
PythonLspHoverInfo PythonLspHover(const std::vector<std::string> &lines, int line, int col);

/**
 * @brief Names the imported object under a cursor by its absolute dotted path, for introspection.
 *
 * Follows the name (or attribute chain) back through this file's own
 * imports: with `import numpy as np`, `np.linalg.norm` is
 * "numpy.linalg.norm"; with `from matplotlib import pyplot as plt`,
 * `plt.plot` is "matplotlib.pyplot.plot". This is how hover reaches past
 * the baked-in stdlib table -- the server hands the path to a real
 * interpreter. Also follows assignments, fixed tuple unpacking and call
 * results whose class is known from a library contract or opts' return
 * metadata. Unknown results and relative imports yield "". Calls in the
 * document are never executed.
 *
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param opts optional external return metadata
 * @return the dotted path, or "" when no importable object or class is known
 */
std::string PythonLspQualifiedName(const std::vector<std::string> &lines, int line, int col,
                                 const PythonLspOptions &opts = PythonLspOptions{});

// --- Document symbols -------------------------------------------------

struct PythonLspSymbol {
    std::string name;
    std::string detail;  // the signature, base classes, or inferred type
    int kind = 13;       // LSP SymbolKind (Class 5, Method 6, Field 8, Function 12, Variable 13, Constant 14)
    int line_start = 0;  // whole definition, for the symbol's `range`
    int line_end = 0;
    int sel_col_start = 0;  // the name itself, for `selectionRange`
    int sel_col_end = 0;
    int sel_line = 0;
    int parent = -1;  // index into the returned vector, -1 for top level
};

/**
 * @brief Lists every class, function, method and module- or class-level binding, in document order with parent links.
 * @param lines the document's text, one entry per line
 * @return one symbol per definition; empty for a document with none
 */
std::vector<PythonLspSymbol> PythonLspSymbols(const std::vector<std::string> &lines);

// --- Folding ----------------------------------------------------------

struct PythonLspFold {
    int start_line = 0;
    int end_line = 0;
    std::string kind;  // "" (a plain region), "comment" or "imports"
};

/**
 * @brief Computes folding ranges for suites, comment runs, the import block and multi-line strings.
 * @param lines the document's text, one entry per line
 * @return every foldable range, in ascending start-line order
 */
std::vector<PythonLspFold> PythonLspFolds(const std::vector<std::string> &lines);

// --- Definition -------------------------------------------------------

struct PythonLspLocation {
    bool found = false;
    // Absolute path of the target file, or "" meaning "this document".
    std::string path;
    int line = 0;
    int col = 0;
};

/**
 * @brief Resolves the name under a cursor position to where it is bound (in this file, or an imported sibling module).
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @param opts filesystem-resolution options (`doc_dir` anchors a sibling module lookup)
 * @return the resolved location, or a default-constructed value with `found == false`
 */
PythonLspLocation PythonLspDefinition(const std::vector<std::string> &lines, int line, int col,
                                      const PythonLspOptions &opts);

/**
 * @brief The absolute module (or `module.name`) an import statement names under the cursor.
 *
 * `from a.b import c as d`: on `a` gives "a", on `b` "a.b", on `c` or `d`
 * "a.b.c"; `import a.b as e` likewise. Relative imports and positions
 * outside an import statement give "".
 */
std::string PythonLspImportTarget(const std::vector<std::string> &lines, int line, int col);

// --- References, highlight and rename ---------------------------------

struct PythonLspReference {
    int line = 0;
    int col_start = 0;
    int col_end = 0;
    bool is_write = false;  // a binding occurrence, for DocumentHighlightKind.Write
};

struct PythonLspReferenceSet {
    bool found = false;
    std::string name;
    // Why a rename must be refused, or "" when it may proceed (a builtin,
    // a keyword, an attribute whose owner is unknown).
    std::string rename_blocked_reason;
    std::vector<PythonLspReference> refs;  // ascending (line, col_start), the definition included
};

/**
 * @brief Finds every occurrence of the binding under a cursor position, within the scope that binding lives in.
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @return the occurrences (definition first in document order), or `found == false` when the cursor is not on a name
 */
PythonLspReferenceSet PythonLspReferences(const std::vector<std::string> &lines, int line, int col);

// --- Semantic tokens --------------------------------------------------

// The semantic-token types this server emits, in the exact order its
// legend declares them (the wire format is an index into that legend --
// see python_lsp_server.cpp). Every name is one of the LSP
// specification's own standard SemanticTokenTypes, so a client that
// knows nothing about mep still recognizes them.
enum class PythonLspTokenType {
    Namespace = 0,  // a module: `import os`, or a `from`-import of a known submodule
    Type,           // a PEP 695 `type Alias = ...`
    Class,
    Parameter,
    Variable,
    Function,
    Method,
};

// The modifiers, likewise legend-ordered. `Declaration` is the standard
// spelling for "this occurrence is the binding itself" rather than a read
// of it. `Implicit` is this server's own addition (the specification lets
// a server extend the modifier legend): `self`/`cls`, which are
// parameters a reader never thinks of as arguments, so a client can keep
// colouring them as the builtins they read as instead of as parameters.
enum class PythonLspTokenModifier { Declaration = 0, Implicit = 1 };

struct PythonLspSemanticToken {
    int line = 0;       // 0-based
    int col_start = 0;  // 0-based byte column, half-open [col_start, col_end)
    int col_end = 0;
    PythonLspTokenType type = PythonLspTokenType::Variable;
    unsigned modifiers = 0;  // bitmask of `1u << static_cast<unsigned>(PythonLspTokenModifier)`
};

/**
 * @brief Classifies every identifier this server can resolve to a binding, so a
 * client can colour by what a name *is* rather than by where it sits.
 *
 * This is the half of syntax colouring a grammar cannot do. A Treesitter query
 * sees that `x` is in a parameter list and that some other `x` is an
 * identifier in an expression; only a scope resolution knows the second one is
 * that same parameter. So the token set is deliberately partial -- it covers
 * the occurrences that resolve to a binding in this file and nothing else:
 *   - A name this server cannot resolve (a builtin, an attribute, a name from
 *     a star import, a name in a string annotation whose columns are inside a
 *     string literal) gets no token at all rather than a guessed one, leaving
 *     whatever the client's own grammar-based pass painted there showing.
 *   - Keywords, literals, strings, comments and operators are never emitted:
 *     every client already has them right, and re-sending them would only
 *     create a second opinion to disagree with.
 *
 * @param lines the document's text, one entry per line
 * @return every classified occurrence in ascending (line, col_start) order, at most one per position
 */
std::vector<PythonLspSemanticToken> PythonLspSemanticTokens(const std::vector<std::string> &lines);

// --- Signature help ---------------------------------------------------

struct PythonLspSignature {
    bool found = false;
    std::string label;          // "connect(host, port=8080, *, timeout=None)"
    std::string documentation;  // the callee's docstring summary, when there is one
    std::vector<std::string> params;  // each parameter's own label, for highlighting
    int active_param = 0;
};

/**
 * @brief Describes the call the cursor sits inside, and which of its parameters the cursor is on.
 * @param lines the document's text, one entry per line
 * @param line 0-based cursor line
 * @param col 0-based cursor byte column
 * @return the signature, or a default-constructed value with `found == false` when the cursor is not in a call
 */
PythonLspSignature PythonLspSignatureHelp(const std::vector<std::string> &lines, int line, int col);

// --- C++ vocabulary adapters -----------------------------------------

using PythonLspVocabView = std::span<const PythonLspVocabEntry>;

inline PythonLspVocabView PythonLspVocabSpan(PythonLspVocab vocab) {
    return {vocab.items, vocab.len};
}

inline PythonLspVocabView PythonLspKeywordVocab() { return PythonLspVocabSpan(python_lsp_keyword_vocab()); }
inline PythonLspVocabView PythonLspBuiltinVocab() { return PythonLspVocabSpan(python_lsp_builtin_vocab()); }
inline PythonLspVocabView PythonLspExceptionVocab() { return PythonLspVocabSpan(python_lsp_exception_vocab()); }
inline PythonLspVocabView PythonLspDunderVocab() { return PythonLspVocabSpan(python_lsp_dunder_vocab()); }
inline PythonLspVocabView PythonLspModuleVocab() { return PythonLspVocabSpan(python_lsp_module_vocab()); }

inline PythonLspVocabView PythonLspModuleMembers(std::string_view name) {
    return PythonLspVocabSpan(python_lsp_module_members(mepc::sv(name)));
}

inline PythonLspVocabView PythonLspTypeMembers(std::string_view name) {
    return PythonLspVocabSpan(python_lsp_type_members(mepc::sv(name)));
}

inline bool PythonLspIsBuiltin(std::string_view name) { return python_lsp_is_builtin(mepc::sv(name)); }

#endif  // __cplusplus
#endif  // MEP_PYTHON_LSP_H
