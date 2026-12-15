#ifndef MEP_PYTHON_AST_H
#define MEP_PYTHON_AST_H

#include <algorithm>
#include <memory>

#include "base/cxx_shim.h"
#include "python_ast_native.h"
#include <string>
#include <vector>

// The front end of mep's own Python language server: a hand-written
// tokenizer and recursive-descent parser for Python 3, plus the syntax
// tree both feed (python_lsp.h is the analysis half that consumes this,
// python_lsp_server.cpp the JSON-RPC wire half).
//
// Why a real parser here, when org_lsp.cpp deliberately refuses to build
// an element tree: Python's interesting mistakes are not local. "This
// name is never defined", "this import is never used", "this local is
// assigned and never read" are all questions about *scopes*, and a scope
// is exactly the thing a line-oriented scan cannot see. So this file pays
// for a tree, and pays for it once -- every feature (diagnostics,
// completion, hover, symbols, folding, definition, references, signature
// help) answers from the same parse.
//
// Scope, named rather than silently omitted:
//   - Syntax coverage is Python 3.12-shaped: comprehensions, walrus,
//     decorators, async/await, positional-only and keyword-only
//     parameters, star-unpacking, annotated assignment, f-strings (their
//     interpolations are parsed as real expressions, see ParsePython's
//     `fstring_parts`), `match`/`case`, `except*`, PEP 695 `type` aliases
//     and bracketed type parameters. Python 2 syntax is not supported and
//     is reported with a message that says so rather than a generic
//     "invalid syntax" (`print x`, `except E, e:`, `<>`).
//   - No evaluation, no imports followed, no type inference beyond "this
//     name was assigned a literal / a call to a class defined in this
//     file". A single file is the whole world; nothing here reads another
//     module's source.
//   - The parser recovers rather than stopping at the first error: an
//     unparsable statement is reported, skipped to the next line at a
//     usable indent, and parsing continues, so a file being typed into
//     still produces symbols and completions for the parts that are fine.
//
// Positions are 0-based lines and 0-based *byte* columns throughout, the
// same convention org_lsp.h documents and for the same reason: mep's LSP
// client feeds `character` straight to a byte column, and the server
// declares `positionEncoding: "utf-8"` to match.

// --- Tokens -----------------------------------------------------------

enum class PyTokKind {
    End,      // end of input
    Newline,  // a logical line ended (never emitted inside brackets)
    Indent,
    Dedent,
    Name,     // identifier that is not a reserved keyword
    Keyword,  // reserved keyword (`if`, `def`, `None`, ...); soft keywords are Name
    Number,
    String,  // any string/bytes literal, prefixes and quotes included in `text`
    Op,      // operator or delimiter
};

struct PyToken {
    PyTokKind kind = PyTokKind::End;
    std::string text;  // exactly the source bytes this token covers
    PyPos start;
    PyPos end;  // exclusive
    // String tokens only: the lowercased prefix letters (`f`, `rb`, ...),
    // so the parser can spot an f-string without re-scanning the text.
    std::string str_prefix;
    // True for a string token whose closing quote is missing; the
    // tokenizer still emits the token (ending at end of line/file) so the
    // parser can keep its place.
    bool unterminated = false;
};

// A lexical problem, reported with the same {code, message} vocabulary
// the rest of the server uses. These are produced by the tokenizer
// itself, before any grammar is involved: unterminated strings, bad
// indentation, tab/space mixing, characters Python has no token for.
struct PySyntaxError {
    PyPos start;
    PyPos end;
    std::string code;
    std::string message;
};

// --- Parse result -----------------------------------------------------

// A run of `#` comment lines, kept out of the tree (Python's grammar has
// no place for them) but needed by folding and by the "this is a comment,
// offer no completions" check.
struct PyComment {
    int line = 0;
    int col = 0;   // byte column of the `#`
    std::string text;  // the comment including its `#`
    bool own_line = false;  // nothing but whitespace before it
};

struct PyParseResult {
    PyNodePtr module;  // always non-null, even for an empty or badly broken file
    std::vector<PySyntaxError> errors;
    std::vector<PyComment> comments;
    // Every token of the file, in order, INDENT/DEDENT/NEWLINE included.
    // Kept because several features are genuinely lexical: "is this
    // position inside a string", signature help's backwards scan for the
    // open call bracket, and the `.`-triggered completion context.
    std::vector<PyToken> tokens;
    // Logical line continuations: for each 0-based physical line, the
    // bracket nesting depth *at its start*. Used by folding and by the
    // indentation checks, which must not treat a continuation line's
    // leading whitespace as indentation.
    std::vector<int> depth_at_line;
};

// C++ adapters for the remaining analysis and test callers.

inline bool IsPythonKeyword(const std::string &name) { return python_is_keyword(mepc::sv(name)); }
inline bool IsPythonIdentStart(unsigned char c) { return python_is_ident_start(c); }
inline bool IsPythonIdentChar(unsigned char c) { return python_is_ident_char(c); }

inline std::vector<PyToken> TokenizePython(const std::vector<std::string> &lines, std::vector<PySyntaxError> *out_errors,
                                    std::vector<PyComment> *out_comments, std::vector<int> *out_depth) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    PythonLexResult native = python_tokenize(views.data(), views.size(), false, out_comments, out_depth);
    const std::unique_ptr<PythonLexResult, decltype(&python_lex_result_free)> owner(&native, python_lex_result_free);
    const auto unclosed = [](const auto &error) { return std::string_view(error.code) == "unclosed-bracket"; };
    bool recover = false;
    if (out_errors) {
        recover = std::any_of(out_errors->begin(), out_errors->end(), unclosed);
        for (size_t i = 0; i < native.errors.len && !recover; ++i) recover = unclosed(native.errors.items[i]);
    }
    if (recover) {
        python_lex_result_free(&native);
        native = python_tokenize(views.data(), views.size(), true, out_comments, out_depth);
        out_errors->clear();
        if (out_comments) out_comments->clear();
    }
    const auto position = [](PythonPosition p) { return PyPos{p.line, p.col}; };
    if (out_errors) {
        for (size_t i = 0; i < native.errors.len; ++i) {
            const auto &error = native.errors.items[i];
            out_errors->push_back({position(error.start), position(error.end), error.code, mepc::to_std(error.message)});
        }
    }
    if (out_comments) {
        for (size_t i = 0; i < native.comments.len; ++i) {
            const auto &comment = native.comments.items[i];
            out_comments->push_back({comment.line, comment.col, mepc::to_std(comment.text), comment.own_line});
        }
    }
    if (out_depth) out_depth->assign(native.depth.items, native.depth.items + native.depth.len);

    static_assert(static_cast<int>(PyTokKind::End) == PY_TOKEN_END &&
                  static_cast<int>(PyTokKind::Newline) == PY_TOKEN_NEWLINE &&
                  static_cast<int>(PyTokKind::Indent) == PY_TOKEN_INDENT &&
                  static_cast<int>(PyTokKind::Dedent) == PY_TOKEN_DEDENT &&
                  static_cast<int>(PyTokKind::Name) == PY_TOKEN_NAME &&
                  static_cast<int>(PyTokKind::Keyword) == PY_TOKEN_KEYWORD &&
                  static_cast<int>(PyTokKind::Number) == PY_TOKEN_NUMBER &&
                  static_cast<int>(PyTokKind::String) == PY_TOKEN_STRING &&
                  static_cast<int>(PyTokKind::Op) == PY_TOKEN_OP);
    std::vector<PyToken> tokens;
    tokens.reserve(native.tokens.len);
    for (size_t i = 0; i < native.tokens.len; ++i) {
        const auto &token = native.tokens.items[i];
        tokens.push_back({static_cast<PyTokKind>(token.kind), mepc::to_std(token.text), position(token.start),
                          position(token.end), mepc::to_std(token.str_prefix), token.unterminated});
    }
    return tokens;
}

inline PyParseResult ParsePython(const std::vector<std::string> &lines) {
    std::vector<StrView> views;
    views.reserve(lines.size());
    for (const auto &line : lines) views.push_back(mepc::sv(line));
    PythonParseResult native = python_parse(views.data(), views.size());
    const std::unique_ptr<PythonParseResult, decltype(&python_parse_result_free)> owner(&native, python_parse_result_free);
    PyParseResult result;
    result.module.reset(native.module);
    native.module = nullptr;
    const auto position = [](PythonPosition p) { return PyPos{p.line, p.col}; };
    for (size_t i = 0; i < native.lex.errors.len; ++i) {
        const auto &error = native.lex.errors.items[i];
        result.errors.push_back({position(error.start), position(error.end), error.code, mepc::to_std(error.message)});
    }
    for (size_t i = 0; i < native.lex.comments.len; ++i) {
        const auto &comment = native.lex.comments.items[i];
        result.comments.push_back({comment.line, comment.col, mepc::to_std(comment.text), comment.own_line});
    }
    for (size_t i = 0; i < native.lex.tokens.len; ++i) {
        const auto &token = native.lex.tokens.items[i];
        result.tokens.push_back({static_cast<PyTokKind>(token.kind), mepc::to_std(token.text), position(token.start),
                                 position(token.end), mepc::to_std(token.str_prefix), token.unterminated});
    }
    result.depth_at_line.assign(native.lex.depth.items, native.lex.depth.items + native.lex.depth.len);
    return result;
}

#endif  // MEP_PYTHON_AST_H
